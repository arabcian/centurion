// The System Tools of the Health tab: the catalog, one open tool, favorites and the tools used last.
#include "dials.h"
#include "glyphs.h"
#include "healthtab.h"
#include "healthtab_parts.h"
#include "pageparts.h"
#include "pagerefresh.h"
#include "perfprobe.h"
#include "theme.h"
#include "toolcatalog.h"
#include "wraprow.h"

#include <QComboBox>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <utility>

// Collapsed System Tools groups live only for the running session: every start begins with all
// groups collapsed and nothing is written to disk.
static QStringList &collapsedToolGroups() {
    static QStringList ids = [] {
        QStringList all;
        for (const auto area : toolcatalog::areas()) all << QString::number(int(area));
        return all;
    }();
    return ids;
}

static QString areaGlyph(toolcatalog::Area area) {
    using A = toolcatalog::Area;
    switch (area) {
    case A::Cpu: return QStringLiteral("cores");
    case A::Graphics: return QStringLiteral("card");
    case A::Storage: return QStringLiteral("disk");
    case A::Network: return QStringLiteral("wifi");
    case A::Power: return QStringLiteral("battery");
    case A::Devices: return QStringLiteral("usb");
    case A::Firmware: return QStringLiteral("shield");
    case A::System: break;
    }
    return QStringLiteral("folder");
}

QString toolGlyph(const QString &key) {
    static const QHash<QString, const char *> GLYPHS = {
        {QStringLiteral("Memory"), "memory"}, {QStringLiteral("Memory Architecture Explorer"), "ranges"}, {QStringLiteral("DMI"), "chip"},
        {QStringLiteral("NVIDIA module parameters"), "sliders"}, {QStringLiteral("Graphics"), "pulse"}, {QStringLiteral("EDID / VRR"), "display"},
        {QStringLiteral("SMART details"), "overview"}, {QStringLiteral("Storage tuning"), "sliders"}, {QStringLiteral("Network tuning"), "globe"},
        {QStringLiteral("Sensors"), "temp"}, {QStringLiteral("Thermal"), "fan"}, {QStringLiteral("Power Limit Source Map"), "limit"},
        {QStringLiteral("USB-C PD / Charger Inspector"), "plug"}, {QStringLiteral("PCI"), "chip"}, {QStringLiteral("PCIe detail"), "list"},
        {QStringLiteral("PCIe Link Negotiation Lab"), "link"}, {QStringLiteral("Kernel"), "terminal"},
        {QStringLiteral("Kernel Feature & Firmware Check"), "checklist"}, {QStringLiteral("ACPI / WMI Firmware Browser"), "table"},
        {QStringLiteral("Firmware updates"), "sync"}, {QStringLiteral("Security"), "lock"}, {QStringLiteral("Kernel tuning"), "sliders"},
        {QStringLiteral("Hardware snapshot"), "save"}, {QStringLiteral("PipeWire Audio Doctor"), "audio"}};
    const char *own = GLYPHS.value(key);
    return own ? QString::fromLatin1(own) : areaGlyph(toolcatalog::tool(key).area);
}

QString toolDescription(QWidget *page, const QString &key) {
    QString tip = page->property("toolAbout").toString();
    const QStringList badges = toolcatalog::badges(toolcatalog::tool(key).flags);
    if (!badges.isEmpty()) tip += (tip.isEmpty() ? QString() : QStringLiteral("\n\n")) + badges.join(QStringLiteral(" · "));
    return tip;
}

// A diagnostic entry is a real, content-sized card.  Using a QPushButton with
// child QLabel layouts caused descriptions to be cropped in compact grid cells:
// QPushButton's own sizeHint does not reliably account for those child layouts.
// This focusable QFrame calculates its height from its label layout and supports
// mouse and keyboard activation without imposing a fixed or maximum height.
class DiagnosticEntryCard final : public QFrame {
public:
    void setActivation(std::function<void()> activation) { activation_ = std::move(activation); }

protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) event->accept();
        else QFrame::mousePressEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && rect().contains(event->position().toPoint())) {
            event->accept();
            const auto action = activation_;  // the action may navigate away from this card
            if (action) action();
            return;
        }
        QFrame::mouseReleaseEvent(event);
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Space) {
            event->accept();
            const auto action = activation_;
            if (action) action();
            return;
        }
        QFrame::keyPressEvent(event);
    }

private:
    std::function<void()> activation_;
};

// System tools: a catalog (search, pinned, recent, tools by area) and a tool view with a path back.
// No second navigation tree: the rail stays the only list, and tools keep their LazyWidget (nothing runs
// until a tool is opened by the user).
void HealthTab::buildToolDirectory() {
    toolDirectory_ = new QWidget;
    auto *directoryLayout = new QVBoxLayout(toolDirectory_);
    directoryLayout->setContentsMargins(10, 9, 10, 9);
    directoryLayout->setSpacing(7);
    toolMode_ = new QStackedWidget;
    directoryLayout->addWidget(toolMode_, 1);
    toolMode_->addWidget(buildToolCatalog());
    toolMode_->addWidget(buildToolView());
}

QWidget *HealthTab::buildToolCatalog() {
    auto *catalogView = new QWidget;
    auto *catalogLayout = new QVBoxLayout(catalogView);
    catalogLayout->setContentsMargins(0, 0, 0, 0);
    catalogLayout->setSpacing(7);
    // Keep search in a stable position while the directory itself scrolls. A complete tool can
    // still be opened in one click; browsing never launches commands or wakes the dGPU.
    auto *directoryHeader = new QLabel(tr("System Tools"));
    directoryHeader->setObjectName(QStringLiteral("healthDirectoryTitle"));
    QFont directoryFont = directoryHeader->font();
    directoryFont.setBold(true);
    directoryFont.setPointSize(directoryFont.pointSize() + 4);
    directoryHeader->setFont(directoryFont);
    catalogLayout->addWidget(directoryHeader);
    directoryHeader->setVisible(!theme::experimentalEnabled());  // Studio: the line above every page names it
    auto *directoryHint = new QLabel(tr("Click a tool to open it, or a category to read what its tools do. Opening a tool may start a check."));
    directoryHint->setWordWrap(true);
    directoryHint->setProperty("role", "muted");
    catalogLayout->addWidget(directoryHint);
    toolSearch_ = new QLineEdit;
    toolSearch_->setPlaceholderText(tr("Search by symptom, device or code, e.g. flicker, SSD, Xid 79"));
    toolSearch_->setClearButtonEnabled(true);
    toolSearch_->setObjectName(QStringLiteral("healthToolSearch"));
    toolSearch_->setMinimumHeight(35);
    theme::setLiveSheet(toolSearch_, [] { return QStringLiteral("QLineEdit#healthToolSearch{border:1px solid %1;border-radius:9px;"
                                               "padding:7px 12px;background:%2;}"
                                               "QLineEdit#healthToolSearch:focus{border:1px solid %3;}")
                               .arg(theme::BORDER, theme::WELL, theme::ACCENT); });
    catalogLayout->addWidget(toolSearch_);
    auto *catalogFocus = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F), this);
    catalogFocus->setContext(Qt::WidgetWithChildrenShortcut);
    connect(catalogFocus, &QShortcut::activated, toolSearch_, [this] {
        showPage(toolDirectory_);
        showToolCatalog();
        toolSearch_->setFocus();
        toolSearch_->selectAll();
    });
    // Filters stay in place as results change, preserving keyboard focus and the search cursor.
    auto *filters = new QHBoxLayout;
    auto *toolScope = new QComboBox;
    toolScope->setObjectName(QStringLiteral("healthToolScope"));
    toolScope->setAccessibleName(tr("Tool filter"));
    toolScope->addItem(tr("All Tools"), QStringLiteral("all"));
    toolScope->addItem(tr("Favorites"), QStringLiteral("pinned"));
    toolScope->addItem(tr("Recent"), QStringLiteral("recent"));
    toolScope->addItem(tr("Read-only"), QStringLiteral("safe"));
    toolScope->addItem(tr("Changes settings"), QStringLiteral("changes"));
    glyphs::items(toolScope, {"wrench", "star", "history", "lock", "sliders"});
    filters->addWidget(toolScope);
    auto *areaBox = new QComboBox;
    areaBox->setObjectName(QStringLiteral("healthToolAreaFilter"));
    areaBox->setAccessibleName(tr("Category"));
    areaBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    areaBox->setMinimumContentsLength(12);
    areaBox->addItem(tr("All categories"), -1);
    glyphs::items(areaBox, {"list"});
    for (const auto area : toolcatalog::areas()) {
        areaBox->addItem(toolcatalog::areaName(area), int(area));
        if (theme::experimentalEnabled()) areaBox->setItemIcon(areaBox->count() - 1, glyphs::icon(areaGlyph(area)));
    }
    filters->addWidget(areaBox, 1);
    groupsButton_ = new QPushButton;
    filters->addWidget(groupsButton_);
    resetTools_ = new QPushButton(tr("Clear filters"));
    glyphs::button(resetTools_, "filter");
    resetTools_->hide();
    filters->addWidget(resetTools_);
    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        delete filters;
        toolSearch_->setFixedWidth(420);
        toolScope->setMinimumWidth(190);
        areaBox->setFixedWidth(230);
        directoryHint->setAlignment(Qt::AlignCenter);
        catalogLayout->insertWidget(0, (new ActionBar(toolScope, toolSearch_, strip({resetTools_, areaBox, groupsButton_})))->bare(HEAD_ROW));
    } else
    catalogLayout->addLayout(filters);
    auto filterTools = [this, toolScope, areaBox] {
        toolFilter_ = toolScope->currentData().toString();
        toolAreaFilter_ = areaBox->currentData().toInt();
        rebuildToolCatalog();
        toolScroll_->verticalScrollBar()->setValue(0);
    };
    connect(toolScope, &QComboBox::currentIndexChanged, this, filterTools);
    connect(areaBox, &QComboBox::currentIndexChanged, this, filterTools);
    connect(resetTools_, &QPushButton::clicked, this, [this, toolScope, areaBox, filterTools] {
        const QSignalBlocker a(toolScope), b(areaBox);
        toolScope->setCurrentIndex(0);
        areaBox->setCurrentIndex(0);
        toolSearch_->clear();
        filterTools();
        toolSearch_->setFocus();
    });
    connect(groupsButton_, &QPushButton::clicked, this, [this] {
        QStringList &ids = collapsedToolGroups();
        if (ids.isEmpty())
            for (const auto area : toolcatalog::areas()) ids << QString::number(int(area));
        else ids.clear();
        rebuildToolCatalog();
        toolScroll_->verticalScrollBar()->setValue(0);
    });
    toolTerms_ = new QLabel;
    toolTerms_->setWordWrap(true);
    toolTerms_->setProperty("role", "muted");
    toolTerms_->setVisible(false);
    catalogLayout->addWidget(toolTerms_);
    toolScroll_ = new QScrollArea;
    toolScroll_->setWidgetResizable(true);
    toolScroll_->setFrameShape(QFrame::NoFrame);
    toolScroll_->viewport()->installEventFilter(this);  // the number of columns follows the width
    new PageRefresh(toolScroll_->viewport(), this, [this] { rebuildToolCatalog(); });
    catalogLayout->addWidget(toolScroll_, 1);
    if (theme::experimentalEnabled()) catalogLayout->addWidget(directoryHint);
    return catalogView;
}

/// The open tool: its name and marks, the way back, and the star.
QWidget *HealthTab::buildToolView() {
    auto *toolView = new QWidget;
    auto *toolLayout = new QVBoxLayout(toolView);
    toolLayout->setContentsMargins(0, 0, 0, 0);
    toolLayout->setSpacing(4);
    auto *toolBar = pageparts::wrapRow();
    // Same arrow as the rail's Back button, so it reads as "back" without depending on the font.
    auto *allTools = new QToolButton;
    allTools->setArrowType(Qt::LeftArrow);
    allTools->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    allTools->setText(tr("All Tools"));
    allTools->setObjectName(QStringLiteral("allTools"));
    if (!theme::experimentalEnabled()) theme::setLiveSheet(allTools, [] { return QStringLiteral("QToolButton#allTools{background:%1;border:1px solid %2;border-radius:7px;padding:3px 9px 3px 5px}"
                                           "QToolButton#allTools:hover{border-color:%3}").arg(theme::BG3, theme::BORDER, theme::ACCENT); });
    allTools->setToolTip(tr("Back to the tool catalog. The open tool keeps its results."));
    connect(allTools, &QToolButton::clicked, this, [this] { showToolCatalog(); });
    toolBar->addWidget(allTools);
    toolPath_ = new QLabel;
    toolPath_->setWordWrap(true);
    QFont pathFont = toolPath_->font();
    pathFont.setBold(true);
    toolPath_->setFont(pathFont);
    toolBar->addWidget(toolPath_, 1);
    toolBadges_ = new QLabel;
    toolBadges_->setWordWrap(true);
    theme::setLiveSheet(toolBadges_, [] { return QStringLiteral("color:%1").arg(theme::WARN); });
    toolBar->addWidget(toolBadges_);
    toolPin_ = new QPushButton;
    toolPin_->setCheckable(true);
    toolPin_->setToolTip(tr("Favorites are listed at the top of the catalog."));
    connect(toolPin_, &QPushButton::clicked, this, [this] { togglePin(); });
    toolBar->addWidget(toolPin_);
    if (theme::experimentalEnabled()) {
        // The header every Health page has: picture and name in the middle, the way back at the left.
        using namespace pageparts;
        toolName_ = new QLabel;
        toolName_->setProperty("role", "title");
        toolPath_->setFont(font());
        toolPath_->setWordWrap(false);
        toolPath_->setProperty("tone", "muted");
        toolBadges_->setWordWrap(false);
        auto *words = new QWidget;
        auto *lines = new QVBoxLayout(words);
        lines->setContentsMargins(0, 0, 0, 0);
        lines->setSpacing(0);
        lines->addWidget(toolName_);
        lines->addWidget(toolPath_);
        toolTile_ = new dials::GlyphTile(QStringLiteral("wrench"), 40);
        delete toolBar;
        toolLayout->setContentsMargins(8, 4, 8, 0);
        toolLayout->addWidget((new ActionBar(allTools, strip({toolTile_, words}, theme::GAP_M), strip({toolBadges_, toolPin_})))->bare());
    } else
    toolLayout->addLayout(toolBar);
    toolPages_ = new QStackedWidget;
    toolLayout->addWidget(toolPages_, 1);
    return toolView;
}

void HealthTab::addTool(QWidget *page, const QString &label, const QString &key) {
    tools_ << Tool{page, key, label};
    toolPages_->addWidget(page);
}

const HealthTab::Tool *HealthTab::toolOf(QWidget *page) const {
    for (const Tool &t : tools_)
        if (t.page == page) return &t;
    return nullptr;
}

const HealthTab::Tool *HealthTab::toolByKey(const QString &key) const {
    for (const Tool &t : tools_)
        if (t.key == key) return &t;
    return nullptr;
}

QStringList HealthTab::toolList(const QString &setting) const {
    QStringList keys;
    for (const QString &k : guiSettings().value(setting).toStringList())
        if (toolByKey(k)) keys << k;  // a tool this system no longer has is skipped, not shown as a dead button
    return keys;
}

void HealthTab::openTool(QWidget *page) {
    perfprobe::HealthSpan toolPerf("health_open_tool");
    const Tool *t = toolOf(page);
    if (!t) return;
    const toolcatalog::Info info = toolcatalog::tool(t->key);
    toolPath_->setText(tr("System Tools › %1 › %2").arg(toolcatalog::areaName(info.area), t->label));
    toolBadges_->setText(toolcatalog::badges(info.flags).join(QStringLiteral(" · ")));
    if (toolTile_) {
        toolTile_->setGlyph(toolGlyph(t->key));
        toolName_->setText(t->label);
        toolPath_->setText(tr("System Tools › %1 › %2").arg(toolcatalog::areaName(info.area), QString()).section(QStringLiteral(" › "), 0, 1));
        toolBadges_->setVisible(!toolBadges_->text().isEmpty());
    }
    const bool pinned = guiSettings().value(QStringLiteral("health/pinned_tools")).toStringList().contains(t->key);
    toolPin_->setChecked(pinned);
    toolPin_->setText(pinned ? tr("★ In Favorites") : tr("☆ Add to Favorites"));
    toolPages_->setCurrentWidget(page);  // a LazyWidget builds (and its tool runs) only now
    toolMode_->setCurrentIndex(1);
    QStringList recent = guiSettings().value(QStringLiteral("health/recent_tools")).toStringList();
    recent.removeAll(t->key);
    recent.prepend(t->key);
    guiSettings().setValue(QStringLiteral("health/recent_tools"), QStringList(recent.mid(0, 6)));
    const QString target = QStringLiteral("tool:") + t->key;
    {
        const bool was = replaying_;
        replaying_ = true;  // the rail's own "page:tools" step is part of this one
        showPage(toolDirectory_);
        replaying_ = was;
    }
    record(target);
    rebuildToolCatalog();
}

void HealthTab::showToolCatalog() {
    const bool alreadyVisible = toolScroll_->isVisible();
    toolMode_->setCurrentIndex(0);
    if (alreadyVisible) rebuildToolCatalog();
    record(QStringLiteral("page:tools"));
}

void HealthTab::togglePin() {
    const Tool *t = toolOf(toolPages_->currentWidget());
    if (!t) return;
    QStringList pinned = guiSettings().value(QStringLiteral("health/pinned_tools")).toStringList();
    if (pinned.contains(t->key)) pinned.removeAll(t->key);
    else pinned << t->key;
    guiSettings().setValue(QStringLiteral("health/pinned_tools"), pinned);
    toolPin_->setChecked(pinned.contains(t->key));
    toolPin_->setText(pinned.contains(t->key) ? tr("★ In Favorites") : tr("☆ Add to Favorites"));
    rebuildToolCatalog();
}

// The directory deliberately presents information before actions. One whole card opens the
// existing page; its star is a separate, keyboard-focusable action and never opens that tool.
QWidget *HealthTab::toolButton(const Tool &t, bool featured, bool pinned) {
    const toolcatalog::Info info = toolcatalog::tool(t.key);
    // A content-sized clickable frame keeps the entire explanation visible and
    // leaves the separate star control independently focusable/clickable.
    auto *card = new DiagnosticEntryCard;
    card->setObjectName(featured ? QStringLiteral("healthFeaturedTool") : QStringLiteral("healthCatalogTool"));
    card->setAccessibleName(tr("Open %1").arg(t.label));
    card->setToolTip(toolDescription(t.page, t.key));
    card->setCursor(Qt::PointingHandCursor);
    card->setFocusPolicy(Qt::StrongFocus);
    if (!theme::experimentalEnabled()) theme::setLiveSheet(card, [card] { return QStringLiteral("QFrame#%1{background:%2;border:1px solid %3;border-radius:10px;}"
                                       "QFrame#%1:hover,QFrame#%1:focus{border-color:%4;}"
                                       "QFrame#%1 QLabel{background:transparent;border:0;}")
                        .arg(card->objectName(), theme::BG2, theme::BORDER, theme::ACCENT_SOFT); });
    card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    QWidget *page = t.page;
    card->setActivation([this, page] { openTool(page); });

    auto *row = new QHBoxLayout(card);
    row->setContentsMargins(featured ? 12 : 10, featured ? 11 : 9, 9, featured ? 11 : 9);
    row->setSpacing(7);
    if (theme::experimentalEnabled()) row->addWidget(new glyphs::Tile(toolGlyph(t.key), 32), 0, Qt::AlignTop);
    auto *textArea = new QWidget;
    textArea->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    // No inner button: let the frame receive a click anywhere on the card body.
    textArea->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto *contents = new QVBoxLayout(textArea);
    contents->setContentsMargins(0, 0, 0, 0);
    contents->setSpacing(5);
    auto *title = new QLabel(t.label);
    title->setTextFormat(Qt::PlainText);
    title->setWordWrap(true);
    theme::setLiveSheet(title, [] { return QStringLiteral("color:%1;font-weight:700;").arg(theme::FG); });
    contents->addWidget(title);
    const QString about = t.page->property("toolAbout").toString().simplified();
    if (!about.isEmpty()) {
        auto *description = new QLabel(about);
        description->setWordWrap(true);
        description->setTextFormat(Qt::PlainText);
        theme::setLiveSheet(description, [] { return QStringLiteral("color:%1;font-size:8pt;").arg(theme::FG_DIM); });
        contents->addWidget(description);  // no line/height cap: never cut off text
    }
    QStringList notes = toolcatalog::badges(info.flags);
    const bool passive = info.flags == 0;
    if (passive) notes << tr("Read-only");
    auto *badge = new QLabel(notes.join(QStringLiteral("  ·  ")));
    badge->setTextFormat(Qt::PlainText);
    badge->setWordWrap(true);
    theme::setLiveSheet(badge, [passive] { return QStringLiteral("color:%1;font-size:8pt;")
                         .arg(passive ? theme::FG_DIM : theme::WARN); });
    contents->addWidget(badge);
    row->addWidget(textArea, 1);

    auto *pin = new QToolButton;
    pin->setObjectName(QStringLiteral("healthCatalogPin"));
    pin->setText(pinned ? QStringLiteral("★") : QStringLiteral("☆"));
    pin->setToolTip(pinned ? tr("Remove from favorites") : tr("Add to favorites"));
    pin->setAccessibleName(pin->toolTip() + QStringLiteral(": ") + t.label);
    pin->setCursor(Qt::PointingHandCursor);
    theme::setLiveSheet(pin, [pinned] { return QStringLiteral("QToolButton#healthCatalogPin{background:transparent;border:none;color:%1;"
                                      "font-size:15pt;padding:4px;}"
                                      "QToolButton#healthCatalogPin:hover{color:%2;}")
                       .arg(pinned ? theme::ACCENT : theme::FG_DIM, theme::ACCENT); });
    connect(pin, &QToolButton::clicked, this, [this, key = t.key] {
        QStringList pinned = guiSettings().value(QStringLiteral("health/pinned_tools")).toStringList();
        if (pinned.contains(key)) pinned.removeAll(key);
        else pinned << key;
        guiSettings().setValue(QStringLiteral("health/pinned_tools"), pinned);
        rebuildToolCatalog();
    });
    row->addWidget(pin, 0, Qt::AlignTop);
    return card;
}

void HealthTab::rebuildToolCatalog() {
    if (!toolScroll_ || !toolSearch_) return;
    if (catalogTimer_) catalogTimer_->stop();
    // Build cards only for visible groups. Hidden (another page, a
    // tool, the window in the tray), the catalog is marked stale and built when it is shown (eventFilter).
    if (!toolScroll_->isVisible()) return;
    perfprobe::HealthSpan catalogPerf("health_catalog_rebuild");
    const QString query = toolSearch_->text().trimmed();
    const bool browsing = query.isEmpty() && toolAreaFilter_ < 0 && toolFilter_ == QLatin1String("all");
    const QStringList collapsed = collapsedToolGroups();
    groupsButton_->setText(collapsed.isEmpty() ? tr("Collapse All") : tr("Expand All"));
    groupsButton_->setVisible(browsing);
    resetTools_->setVisible(!browsing);
    const int width = std::max(toolScroll_->viewport()->width(), 300);
    // Keep room for the tool descriptions and warning badges.
    toolColumns_ = std::clamp(width / 480, 1, 2);
    toolFeaturedColumns_ = std::clamp(width / 390, 1, 3);
    const QString terms = toolcatalog::explainTerms(query);
    toolTerms_->setText(terms);
    toolTerms_->setVisible(!terms.isEmpty());

    auto *catalog = new QWidget;
    catalog->setObjectName(QStringLiteral("healthToolCatalog"));
    auto *v = new QVBoxLayout(catalog);
    v->setContentsMargins(0, 3, 6, 7);
    v->setSpacing(13);

    auto heading = [](const QString &text, const QString &hint) -> QWidget * {
        auto *w = new QWidget;
        auto *layout = new QHBoxLayout(w);
        layout->setContentsMargins(0, 5, 0, 1);
        layout->setSpacing(10);
        auto *title = new QLabel(text);
        QFont f = title->font();
        f.setBold(true);
        f.setPointSize(f.pointSize() + 2);
        title->setFont(f);
        layout->addWidget(title);
        auto *note = new QLabel(hint);
        note->setWordWrap(true);
        theme::setLiveSheet(note, [] { return QStringLiteral("color:%1;font-size:8pt;").arg(theme::FG_DIM); });
        layout->addWidget(note, 1);
        return w;
    };
    const auto pins = toolList(QStringLiteral("health/pinned_tools"));
    const auto recent = toolList(QStringLiteral("health/recent_tools"));
    auto cardsGrid = [this, &pins](const QList<const Tool *> &list, int columns, bool featured) -> QWidget * {
        auto *container = new QWidget;
        auto *g = new QGridLayout(container);
        g->setContentsMargins(0, 0, 0, 0);
        g->setSpacing(7);
        for (int c = 0; c < columns; ++c) g->setColumnStretch(c, 1);
        for (int i = 0; i < list.size(); ++i)
            g->addWidget(toolButton(*list[i], featured, pins.contains(list[i]->key)), i / columns, i % columns);
        return container;
    };
    auto byKeys = [this](const QStringList &keys) {
        QList<const Tool *> result;
        QSet<QString> seen;
        for (const QString &k : keys) {
            if (seen.contains(k)) continue;
            if (const Tool *t = toolByKey(k)) { result << t; seen.insert(k); }
        }
        return result;
    };
    // Names only, one click each: a category's tools are in sight before it is opened, and the last ones used.
    auto chips = [this](const QList<const Tool *> &list) -> QWidget * {
        auto *host = new QWidget;
        auto *row = new pageparts::WrapRow(host);
        row->setLeading(true);
        row->setContentsMargins(4, 0, 4, 0);
        row->setSpacing(6);
        for (const Tool *t : list) {
            auto *chip = new QPushButton(QString(t->label).replace(QLatin1Char('&'), QStringLiteral("&&")));
            chip->setObjectName(QStringLiteral("healthToolChip"));
            chip->setProperty("toolKey", t->key);
            glyphs::button(chip, toolGlyph(t->key).toLatin1().constData());
            chip->setToolTip(toolDescription(t->page, t->key));
            chip->setAccessibleName(tr("Open %1").arg(t->label));
            chip->setCursor(Qt::PointingHandCursor);
            connect(chip, &QPushButton::clicked, this, [this, page = t->page] { openTool(page); });
            row->addWidget(chip);
        }
        row->addStretch(1);
        return host;
    };
    auto matchesFilter = [this, &query, &pins, &recent](const Tool &t) {
        const toolcatalog::Info info = toolcatalog::tool(t.key);
        if (toolAreaFilter_ >= 0 && int(info.area) != toolAreaFilter_) return false;
        if (toolFilter_ == QLatin1String("safe") && info.flags != 0) return false;
        if (toolFilter_ == QLatin1String("changes") && !(info.flags & toolcatalog::ChangesSettings)) return false;
        if (toolFilter_ == QLatin1String("recent") && !recent.contains(t.key)) return false;
        if (toolFilter_ == QLatin1String("pinned") && !pins.contains(t.key)) return false;
        return toolcatalog::matches(query, t.label + QLatin1Char('|') + toolcatalog::areaName(info.area) +
                                   QLatin1Char('|') + t.key, info.keywords);
    };

    if (browsing) {
        const auto favorites = byKeys(pins);
        if (!favorites.isEmpty()) {
            v->addWidget(heading(tr("Favorites"), tr("Only tools you have added to favorites are shown here.")));
            v->addWidget(cardsGrid(favorites, std::min(toolFeaturedColumns_, int(favorites.size())), true));
        }
        QList<const Tool *> last;
        for (const Tool *t : byKeys(recent)) if (!pins.contains(t->key)) last << t;
        if (!last.isEmpty()) {
            v->addWidget(heading(tr("Recently used"), tr("The tools you opened last, newest first.")));
            v->addWidget(chips(last));
        }
    }

    // Cross-links are useful for free search, but must not leak into a filtered tool list.
    bool hasPages = false;
    if (!query.isEmpty() && toolAreaFilter_ < 0 && toolFilter_ == QLatin1String("all")) {
        auto *links = new QGridLayout;
        int count = 0;
        for (const auto &entry : navigationEntries()) {
            if (!entry.target.startsWith(QLatin1String("page:")) || entry.target == QStringLiteral("page:tools")
                || !toolcatalog::matches(query, entry.label, entry.keywords)) continue;
            auto *b = new QPushButton(QString(entry.label).replace(QLatin1Char('&'), QStringLiteral("&&")));
            glyphs::button(b, pageGlyph(entry.target.mid(5)).toLatin1().constData());
            b->setCursor(Qt::PointingHandCursor);
            connect(b, &QPushButton::clicked, this, [this, target = entry.target] { followNavigationTarget(target); });
            links->addWidget(b, count / toolFeaturedColumns_, count % toolFeaturedColumns_);
            ++count;
        }
        hasPages = count > 0;
        if (hasPages) {
            v->addWidget(heading(tr("Health Pages"), tr("Pages of the Health Center that match the search.")));
            v->addLayout(links);
        } else delete links;
    }

    int shown = 0;
    // Recent: the tools in the order they were opened, newest first, instead of by area.
    const bool recentOrder = toolFilter_ == QLatin1String("recent");
    if (recentOrder) {
        QList<const Tool *> list;
        for (const Tool *t : byKeys(recent))
            if (matchesFilter(*t)) list << t;
        if (!list.isEmpty()) {
            shown = int(list.size());
            v->addWidget(heading(tr("Recently used"), tr("The tools you opened last, newest first.")));
            v->addWidget(cardsGrid(list, toolColumns_, false));
        }
    }
    // The closed categories' names share one width, so that their tools line up. Beside the name: arrow, picture, padding.
    QFont categoryFont = font();
    categoryFont.setBold(true);
    int categoryWidth = 0;
    for (const auto area : toolcatalog::areas())
        categoryWidth = std::max(categoryWidth, QFontMetrics(categoryFont).horizontalAdvance(toolcatalog::areaName(area)) + 90);
    for (const toolcatalog::Area area : toolcatalog::areas()) {
        if (recentOrder) break;
        QList<const Tool *> list;
        for (const Tool &t : std::as_const(tools_))
            if (toolcatalog::tool(t.key).area == area && matchesFilter(t)) list << &t;
        if (list.isEmpty()) continue;
        shown += list.size();
        const QString title = toolcatalog::areaName(area);
        const QString areaId = QString::number(static_cast<int>(area));
        const bool expanded = !browsing || !collapsed.contains(areaId);
        auto *section = new QFrame;
        section->setObjectName(QStringLiteral("healthCatalogSection"));
        if (!theme::experimentalEnabled()) theme::setLiveSheet(section, [] { return QStringLiteral("QFrame#healthCatalogSection{background:%1;border:1px solid %2;"
                                            "border-radius:10px;}QFrame#healthCatalogSection QLabel{border:none;background:transparent;}")
                               .arg(theme::BG1, theme::BORDER); });
        auto *sectionLayout = new QVBoxLayout(section);
        sectionLayout->setContentsMargins(7, 6, 7, expanded ? 8 : 6);
        sectionLayout->setSpacing(7);
        auto *groupRow = new QWidget;
        auto *groupLayout = new QHBoxLayout(groupRow);
        groupLayout->setContentsMargins(0, 0, 6, 0);
        groupLayout->setSpacing(6);
        const QString caption = QString(title).replace(QLatin1Char('&'), QStringLiteral("&&"));
        auto *group = new QPushButton(QStringLiteral("%1   %2")
                                      .arg(expanded ? QStringLiteral("▾") : QStringLiteral("▸"), caption));
        group->setObjectName(QStringLiteral("healthToolCategory"));
        if (theme::experimentalEnabled()) {
            group->setIcon(glyphs::icon(areaGlyph(area), glyphs::Engine::Tile));
            group->setIconSize({24, 24});
        }
        group->setAccessibleName(tr("%1 category, %2 tools, %3")
                                  .arg(title).arg(list.size()).arg(expanded ? tr("expanded") : tr("collapsed")));
        group->setCursor(Qt::PointingHandCursor);
        // Matching groups remain open for search/category filters; make this explicit instead
        // of presenting a collapse button that appears to do nothing.
        if (!browsing) {
            group->setText(caption);
            group->setFocusPolicy(Qt::NoFocus);
            group->setAttribute(Qt::WA_TransparentForMouseEvents);
            group->setCursor(Qt::ArrowCursor);
        }
        theme::setLiveSheet(group, [] { return QStringLiteral("QPushButton#healthToolCategory{border:0;background:transparent;"
                                            "font-weight:700;text-align:left;padding:5px 7px;}"
                                            "QPushButton#healthToolCategory:hover{color:%1;}").arg(theme::ACCENT); });
        // With the room for it a closed category is one line: its name, its tools, their number.
        const bool inlineChips = !expanded && width >= 900;
        if (inlineChips) group->setFixedWidth(categoryWidth);
        groupLayout->addWidget(group, inlineChips ? 0 : 1);
        if (inlineChips) groupLayout->addWidget(chips(list), 1);
        auto *itemCount = new QLabel(list.size() == 1 ? tr("1 tool") : tr("%1 tools").arg(list.size()));
        theme::setLiveSheet(itemCount, [] { return QStringLiteral("color:%1;font-size:8pt;").arg(theme::FG_DIM); });
        groupLayout->addWidget(itemCount);
        if (browsing) connect(group, &QPushButton::clicked, this, [this, areaId] {
            QStringList &hidden = collapsedToolGroups();
            if (hidden.contains(areaId)) hidden.removeAll(areaId);
            else hidden << areaId;
            rebuildToolCatalog();
        });
        sectionLayout->addWidget(groupRow);
        if (expanded) sectionLayout->addWidget(cardsGrid(list, toolColumns_, false));
        else if (!inlineChips) sectionLayout->addWidget(chips(list));
        v->addWidget(section);
    }
    if (!shown && !hasPages) {
        auto *none = new QLabel;
        if (query.isEmpty() && toolAreaFilter_ < 0 && toolFilter_ == QLatin1String("pinned"))
            none->setText(tr("Select the star beside a tool to add it to Favorites."));
        else if (query.isEmpty() && toolAreaFilter_ < 0 && toolFilter_ == QLatin1String("recent"))
            none->setText(tr("Tools you open will appear here."));
        else none->setText(tr("No tool matches the current search or filter. Try a device, symptom or error code, or clear the filters."));
        none->setWordWrap(true);
        theme::setLiveSheet(none, [] { return QStringLiteral("color:%1;padding:12px;").arg(theme::FG_DIM); });
        v->addWidget(none);
    }
    v->addStretch();
    // Keep the scroll position while starring a tool or expanding one group.
    const int scrollPos = toolScroll_->verticalScrollBar()->value();
    QWidget *old = toolScroll_->takeWidget();
    toolScroll_->setWidget(catalog);
    toolCatalog_ = catalog;
    // A click can originate inside the old catalog. Destroy it only after the
    // currently executing signal handler returns (prevents a use-after-free).
    if (old) old->deleteLater();
    toolScroll_->verticalScrollBar()->setValue(scrollPos);
}
