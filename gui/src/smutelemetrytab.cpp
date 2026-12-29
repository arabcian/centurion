#include "smutelemetrytab.h"
#include "smartwatch.h"
#include "onscreen.h"

#include "consolelog.h"
#include "pageparts.h"
#include "privileged.h"
#include "simulationguard.h"
#include "smulayout.h"
#include "sysinfo.h"
#include "theme.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QEvent>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QProcess>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <algorithm>
#include <bit>
#include <cmath>
#include <iterator>

namespace {
const QString dash = QStringLiteral("—");
const QStringList groupKeys{QStringLiteral("overview"), QStringLiteral("power"), QStringLiteral("breakdown"),
                            QStringLiteral("rails"), QStringLiteral("voltages"), QStringLiteral("clocks"),
                            QStringLiteral("cores")};
const auto hiddenKey = QStringLiteral("ryzen/smu_telemetry/hidden_groups");
const auto collapsedKey = QStringLiteral("ryzen/smu_telemetry/collapsed_groups");
const auto legacyHiddenKey = QStringLiteral("smu_telemetry/hidden");
const auto legacyFoldedKey = QStringLiteral("smu_telemetry/folded");
constexpr int gap = 8;
constexpr int rowHeight = 24;
constexpr int headingHeight = 44;  // Experimental: the heading box of both pages
constexpr int slotsPerTable = 8;
constexpr int rawWords = 0x994 / 4;
constexpr int rawColumns = 4;
constexpr int maxRawGroups = 4;
constexpr int usageRole = Qt::UserRole;
// Sources of the candidate mappings, named in tooltips.
const auto ryzenAdj = QStringLiteral("RyzenAdj mobile header");
const auto gnrDual = QStringLiteral("GNR-SMU 0x620205 profile");
const auto gnrSingle = QStringLiteral("GNR-SMU 0x620105 map");
const auto zenMaster = QStringLiteral("ZenMaster");
const auto svi3 = QStringLiteral("ZenStates-Core SVI3 block");

QSettings settings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"),
                     QStringLiteral("gui"));
}

QString smuSheet() {
    return QStringLiteral(R"(
        QWidget#smuTelemetry QLabel, QWidget#smuTelemetry QCheckBox,
        QWidget#smuTelemetry QToolButton, QWidget#smuTelemetry QPushButton,
        QWidget#smuTelemetry QTableWidget { font-size: %4pt; }
        QWidget#smuTelemetry QLabel[smuTitle="true"] { font-size: %4pt; font-weight: 600; }
        QWidget#smuTelemetry QFrame[smuCard="true"] {
            background: %1; border: 1px solid %2; border-radius: 6px;
        }
        QWidget#smuTelemetry QToolButton, QWidget#smuTelemetry QPushButton { padding: 0 4px; }
        QWidget#smuTelemetry QToolButton[smuControl="true"] { padding: 0; }
        QWidget#smuTelemetry QTableView { padding: 0; }
        QWidget#smuTelemetry QTableView::item { padding: 0 4px; }
        QWidget#smuTelemetry QTableView::item:disabled { color: %5; }
        QWidget#smuTelemetry QHeaderView::section { font-size: %4pt; padding: 0 4px; }
        QFrame#smuLiveIndicator { background: %3; border-radius: 3px; }
    )").arg(theme::BG1, theme::BORDER_SOFT, theme::OK).arg(theme::typographyPreference().points).arg(theme::MUTED)
        + (theme::experimentalEnabled() ? theme::panelSheet(QStringLiteral("QWidget#smuTelemetry QFrame[smuCard=\"true\"]"))
              + QStringLiteral("QWidget#smuTelemetry QToolButton#smuGroups { padding: 0 24px 0 12px; min-height: 26px; }"
                               "QWidget#smuTelemetry QToolButton#smuGroups::menu-indicator { subcontrol-origin: padding; subcontrol-position: right center; right: 8px; }"
                               "QWidget#smuTelemetry QLabel[role=\"telemetryValue\"] { font-size: 14pt; }")
            : QString());
}

QFont numberFont() {
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPointSize(theme::typographyPreference().points);
    return font;
}

QJsonValue lookup(const QJsonObject &sample, const QString &path) {
    QJsonValue value = sample;
    for (const auto &key : path.split(QLatin1Char('.'))) value = value.toObject().value(key);
    return value;
}

QString display(const QJsonValue &value, int decimals, const QString &unit = {}, double scale = 1) {
    if (!value.isDouble()) return dash;
    const QString number = QLocale().toString(value.toDouble() * scale, 'f', decimals);
    return unit.isEmpty() ? number : number + QLatin1Char(' ') + unit;
}

QString candidateTip(const QString &source) {
    return SmuTelemetryTab::tr("Candidate mapping · %1").arg(source);
}

class CpuNameLabel final : public QLabel {
public:
    explicit CpuNameLabel(const QString &name) : QLabel(name), name_(name) {
        setTextFormat(Qt::PlainText);
        setToolTip(name);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }

protected:
    void resizeEvent(QResizeEvent *event) override {
        QLabel::resizeEvent(event);
        setText(fontMetrics().elidedText(name_, Qt::ElideRight, contentsRect().width()));
    }

private:
    const QString name_;
};

class LimitDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        const auto usage = index.data(usageRole);
        if (!usage.isValid()) return;
        const double ratio = usage.toDouble();
        const QColor color(ratio >= 1.0 ? theme::DANGER : ratio >= 0.85 ? theme::WARN : theme::ACCENT_SOFT);
        const int width = option.rect.width() - 8;
        const int filled = qRound(std::clamp(ratio, 0.0, 1.0) * width);
        const QRect track(option.rect.left() + 4, option.rect.bottom() - 2, width, 2);
        painter->fillRect(track, QColor(theme::BORDER_SOFT));
        painter->fillRect(QRect(track.topLeft(), QSize(filled, track.height())), color);
    }
};

// Keeps every column at least as wide as its content and hands the spare
// width to the label column or, with `spread`, evenly to the numeric columns.
class FitTable final : public QTableWidget {
public:
    FitTable(int rows, int columns, bool spread) : QTableWidget(rows, columns), spread_(spread) {}
    QList<int> widths;

protected:
    void resizeEvent(QResizeEvent *event) override {
        QTableWidget::resizeEvent(event);
        const int columns = int(widths.size());
        int spare = viewport()->width();
        for (int width : widths) spare -= width;
        spare = std::max(0, spare);
        const int shared = spread_ ? columns - 1 : 1;
        for (int column = 0; column < columns; ++column) {
            int extra = 0;
            if (!spread_ && column == 0) extra = spare;
            if (spread_ && column > 0) extra = spare / shared + (column <= spare % shared ? 1 : 0);
            horizontalHeader()->resizeSection(column, widths[column] + extra);
        }
    }

private:
    const bool spread_;
};

// A hairline before each column group of the raw table after the first.
class GroupEdgeDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        if (index.column() == 0 || index.column() % rawColumns) return;
        painter->setPen(QColor(theme::BORDER));
        painter->drawLine(option.rect.topLeft(), option.rect.bottomLeft());
    }
};

void fitTableHeight(QTableWidget *view) {
    view->setFixedHeight(rowHeight * (view->rowCount() + 1) + 2 * view->frameWidth());
}

// Sensor label column on the left, numeric columns on the right.
QTableWidget *table(const QStringList &rows, const QStringList &columns, const QStringList &examples,
                    bool spread = false) {
    auto *view = new FitTable(int(rows.size()), int(columns.size()), spread);
    view->setHorizontalHeaderLabels(columns);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setSelectionMode(QAbstractItemView::NoSelection);
    view->setFocusPolicy(Qt::NoFocus);
    view->setAlternatingRowColors(true);
    view->setShowGrid(false);
    view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->verticalHeader()->hide();
    view->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    view->verticalHeader()->setMinimumSectionSize(rowHeight);
    view->verticalHeader()->setDefaultSectionSize(rowHeight);
    auto *header = view->horizontalHeader();
    header->setFixedHeight(rowHeight);
    header->setMinimumSectionSize(0);
    header->setSectionResizeMode(QHeaderView::Fixed);
    QFont labelFont = view->font();
    labelFont.setPointSize(theme::typographyPreference().points);
    const QFontMetrics labels(labelFont);
    labelFont.setBold(true);
    const QFontMetrics headings(labelFont);
    const QFont mono = numberFont();
    const QFontMetrics numbers(mono);
    int labelWidth = headings.horizontalAdvance(columns.first()) + 16;
    for (const auto &row : rows) labelWidth = std::max(labelWidth, labels.horizontalAdvance(row) + 16);
    view->widths = {labelWidth};
    for (int column = 1; column < columns.size(); ++column) {
        view->widths.append(std::max(headings.horizontalAdvance(columns[column]),
                                     numbers.horizontalAdvance(examples[column - 1])) + 16);
        view->horizontalHeaderItem(column)->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    }
    int width = 0;
    for (int column = 0; column < columns.size(); ++column) {
        header->resizeSection(column, view->widths[column]);
        width += view->widths[column];
    }
    view->horizontalHeaderItem(0)->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    view->setMinimumWidth(width + 2 * view->frameWidth());
    fitTableHeight(view);
    for (int row = 0; row < rows.size(); ++row) {
        view->setItem(row, 0, new QTableWidgetItem(rows[row]));
        for (int column = 1; column < columns.size(); ++column) {
            auto *item = new QTableWidgetItem(dash);
            item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            item->setFont(mono);
            view->setItem(row, column, item);
        }
    }
    return view;
}

QLabel *valueLabel(const QString &example) {
    auto *label = new QLabel(dash);
    label->setTextFormat(Qt::PlainText);
    const auto mono = numberFont();
    label->setFont(mono);
    label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    label->setFixedWidth(QFontMetrics(mono).horizontalAdvance(example) + 2);
    return label;
}

QLabel *mutedLabel(const QString &text) {
    auto *label = new QLabel(text);
    label->setProperty("role", "muted");
    return label;
}

/// Experimental: the page's heading, its state and its controls in one box. The state takes the free middle, so a
/// message neither floats between the boxes nor moves them.
QLabel *statusLine() {
    auto *line = theme::experimentalEnabled() ? new pageparts::Line : new QLabel;
    line->setTextFormat(Qt::PlainText);
    line->setWordWrap(!theme::experimentalEnabled());
    return line;
}
} // namespace

SmuTelemetryTab::SmuTelemetryTab(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("smuTelemetry"));
    theme::setLiveSheet(this, smuSheet);
    // The raw table is a separate page; see rawView().
    rawView_ = new QWidget(this);
    rawView_->hide();
    rawView_->setObjectName(QStringLiteral("smuTelemetry"));
    theme::setLiveSheet(rawView_, smuSheet);
    rawView_->installEventFilter(this);
    freshness_ = new QTimer(this);
    freshness_->setSingleShot(true);
    freshness_->setInterval(3500);
    pause_ = new onscreen::PollPause(this, [this] { updateStream(); }, [this] { updateStream(); });
    connect(freshness_, &QTimer::timeout, this, [this] { showStatus(tr("No new SMU sample received.")); });
}

// The pages' widgets are made when one of them is first shown: a monitor nobody opens costs nothing at
// start-up (about a fifth of the window's styling work).
void SmuTelemetryTab::build() {
    if (built_) return;
    built_ = true;

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(gap, 6, gap, 6);
    root->setSpacing(gap);

    auto *groupButton = new QToolButton;
    groupButton->setText(tr("Groups"));
    groupButton->setObjectName(QStringLiteral("smuGroups"));
    groupButton->setFocusPolicy(Qt::StrongFocus);
    groupButton->setPopupMode(QToolButton::InstantPopup);
    auto *menu = new QMenu(groupButton);
    auto *menuAction = new QWidgetAction(menu);
    auto *menuContent = new QWidget;
    auto *options = new QVBoxLayout(menuContent);
    options->setContentsMargins(8, 6, 8, 6);
    options->setSpacing(2);
    menuAction->setDefaultWidget(menuContent);
    menu->addAction(menuAction);
    groupButton->setMenu(menu);

    const bool studio = theme::experimentalEnabled();
    status_ = statusLine();
    retry_ = new QPushButton(tr("Retry"));
    retry_->hide();
    connect(retry_, &QPushButton::clicked, this, &SmuTelemetryTab::startStream);
    if (!studio) {
        auto *heading = new QHBoxLayout;
        auto *title = new QLabel(tr("SMU Telemetry"));
        title->setProperty("smuTitle", true);
        heading->addWidget(title);
        heading->addStretch();
        heading->addWidget(groupButton);
        root->addLayout(heading);
        auto *statusRow = new QHBoxLayout;
        statusRow->addWidget(status_, 1);
        statusRow->addWidget(retry_);
        root->addLayout(statusRow);
    }

    scroll_ = new QScrollArea;
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    auto *content = new QWidget;
    auto *stack = new QVBoxLayout(content);
    stack->setContentsMargins(0, 0, 0, 0);
    cardRows_ = new QVBoxLayout;
    cardRows_->setSpacing(gap);
    stack->addLayout(cardRows_);
    stack->addStretch();
    scroll_->setWidget(content);
    root->addWidget(scroll_, 1);

    const QStringList titles{tr("Overview"), tr("Power and Limits"), tr("Power Breakdown"), tr("Supply Rails"),
                             tr("Voltages"), tr("Clocks"), tr("Cores")};
    const auto prefs = settings();
    const auto hidden = prefs.value(hiddenKey, prefs.value(legacyHiddenKey)).toStringList();
    for (int i = 0; i < GroupCount; ++i) {
        auto *check = new QCheckBox(titles[i], menuContent);
        const bool fixed = studio && i == Overview;  // the box that holds the Groups button
        check->setChecked(fixed || !hidden.contains(groupKeys[i]));
        if (fixed) check->hide();
        else options->addWidget(check);
        groups_[i].check = check;
        connect(check, &QCheckBox::toggled, this, [this] { updateGroups(); saveGroups(); });
    }
    auto *reset = new QPushButton(tr("Reset to default"), menuContent);
    options->addWidget(reset);
    connect(reset, &QPushButton::clicked, this, [this] {
        for (auto &group : groups_) {
            const QSignalBlocker blocker(group.check);
            group.check->setChecked(true);
        }
        updateGroups();
        saveGroups();
    });

    // A card with a title, an optional candidate tag and a hide button. The
    // returned header row takes extra widgets before the hide button.
    const auto card = [&](GroupId id, const QString &title, bool candidate, QVBoxLayout **body) {
        auto *frame = new QFrame(content);
        frame->setProperty("smuCard", true);
        frame->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto *layout = new QVBoxLayout(frame);
        layout->setContentsMargins(gap, 5, gap, gap);
        layout->setSpacing(5);
        auto *header = new QHBoxLayout;
        header->setSpacing(4);
        auto *label = new QLabel(title);
        label->setProperty("smuTitle", true);
        header->addWidget(label);
        if (candidate) {
            auto *tag = mutedLabel(tr("candidate"));
            tag->setToolTip(tr("Candidate mapping"));
            header->addWidget(tag);
        }
        header->addStretch();
        layout->addLayout(header);
        *body = layout;
        groups_[id].cards.append(frame);
        return header;
    };
    const auto hideButton = [this](QHBoxLayout *header, GroupId id) {
        auto *button = new QToolButton;
        button->setProperty("smuControl", true);
        button->setFixedSize(rowHeight - 2, rowHeight - 2);
        button->setFocusPolicy(Qt::StrongFocus);
        button->setText(QStringLiteral("×"));
        button->setToolTip(tr("Hide %1").arg(groups_[id].check->text()));
        button->setAccessibleName(button->toolTip());
        header->addWidget(button);
        auto *check = groups_[id].check;
        connect(button, &QToolButton::clicked, check, [check] { check->setChecked(false); });
    };

    // Overview: identity line and one row of equal tiles. Experimental: the identity line alone, the readings stand
    // over every page of the Ryzen tab (RyzenTab) and the clocks in their own card. It is the page's heading there: it
    // stands still over the scrolling cards and cannot be hidden.
    QVBoxLayout *overview = nullptr;
    auto *overviewHeader = card(Overview, studio ? tr("SMU Telemetry") : titles[Overview], false, &overview);
    const QString cpu = sysinfo::cpuModel().value_or(tr("Unknown CPU model"));
    overviewHeader->insertWidget(1, new CpuNameLabel(cpu), 1);
    if (studio) {
        overviewHeader->insertWidget(2, status_, 2);
        overviewHeader->insertWidget(3, retry_);
    }
    version_ = mutedLabel({});
    version_->setTextFormat(Qt::PlainText);
    overviewHeader->addWidget(version_);
    live_ = new QWidget;
    auto *liveLayout = new QHBoxLayout(live_);
    liveLayout->setContentsMargins(0, 0, 0, 0);
    liveLayout->setSpacing(3);
    auto livePolicy = live_->sizePolicy();
    livePolicy.setRetainSizeWhenHidden(true);
    live_->setSizePolicy(livePolicy);
    auto *dot = new QFrame;
    dot->setObjectName(QStringLiteral("smuLiveIndicator"));
    dot->setFixedSize(6, 6);
    liveLayout->addWidget(dot);
    liveLayout->addWidget(new QLabel(tr("Live")));
    overviewHeader->addWidget(live_);
    timestamp_ = valueLabel(QStringLiteral("23:59:59"));
    overviewHeader->addWidget(timestamp_);
    if (studio) {
        overviewHeader->addWidget(groupButton);
        auto *box = groups_[Overview].cards.takeFirst();
        overview->setContentsMargins(gap, 0, gap, 0);
        overview->setSpacing(0);
        box->setMinimumHeight(headingHeight);
        root->insertWidget(0, box);
    } else {
        hideButton(overviewHeader, Overview);
    }
    tileGrid_ = new QGridLayout;
    tileGrid_->setSpacing(gap);
    overview->addLayout(tileGrid_);
    const struct { const char *caption, *path; int decimals; const char *unit, *example; } tiles[] = {
        {"Tctl", "limits.tctl.value", 2, "°C", "115.00 °C"}, {"PPT", "limits.ppt_fast.value", 2, "W", "500.00 W"},
        {"TDC", "limits.tdc.value", 2, "A", "400.00 A"}, {"FCLK", "clocks.fclk", 0, "MHz", "9,999 MHz"},
        {"UCLK", "clocks.uclk", 0, "MHz", "9,999 MHz"}, {"MCLK", "clocks.mclk", 0, "MHz", "9,999 MHz"},
    };
    for (const auto &spec : tiles) {
        if (theme::experimentalEnabled()) break;
        auto *frame = new QFrame;
        frame->setObjectName(QStringLiteral("telemetryReading"));
        auto *layout = new QVBoxLayout(frame);
        layout->setContentsMargins(gap, 4, gap, 4);
        layout->setSpacing(1);
        auto *caption = mutedLabel(QString::fromUtf8(spec.caption));
        caption->setAlignment(Qt::AlignCenter);
        layout->addWidget(caption);
        auto *value = new QLabel(dash);
        value->setTextFormat(Qt::PlainText);
        value->setProperty("role", "telemetryValue");
        value->setAlignment(Qt::AlignCenter);
        value->setAccessibleName(caption->text());
        layout->addWidget(value);
        frame->ensurePolished();
        value->ensurePolished();
        tileMinWidth_ = std::max(tileMinWidth_, value->fontMetrics().horizontalAdvance(
            QString::fromUtf8(spec.example)) + 2 * gap + 8);
        tileFrames_.append(frame);
        tiles_.append({value, QString::fromUtf8(spec.path), QString::fromUtf8(spec.unit), spec.decimals});
    }

    const auto readout = [&](GroupId id, bool candidate, const QStringList &columns, const QStringList &examples,
                             const QList<Line> &lines, bool bars = false) {
        QVBoxLayout *body = nullptr;
        hideButton(card(id, titles[id], candidate, &body), id);
        QStringList labels;
        for (const auto &line : lines) labels.append(line.label);
        auto *view = table(labels, columns, examples);
        for (int row = 0; row < lines.size(); ++row) {
            if (lines[row].source.isEmpty()) continue;
            auto *item = view->item(row, 0);
            item->setToolTip(candidateTip(lines[row].source));
            if (candidate) continue;
            QFont italic = item->font();
            italic.setItalic(true);
            item->setFont(italic);
        }
        if (bars) view->setItemDelegateForColumn(1, new LimitDelegate(view));
        body->addWidget(view);
        body->addStretch();
        readouts_.append({id, view, lines, bars});
        return view;
    };
    const QString w = QStringLiteral("999.99"), v = QStringLiteral("9.999"), mhz = QStringLiteral("99,999");
    const auto pair = [](const char *key) {
        const QString base = QStringLiteral("limits.%1.").arg(QLatin1String(key));
        return QStringList{base + QStringLiteral("value"), base + QStringLiteral("limit")};
    };
    readout(Power, false, {tr("Sensor"), tr("Reading"), tr("Limit")}, {w, w}, {
        {QStringLiteral("PPT Fast (W)"), pair("ppt_fast")},
        {QStringLiteral("PPT Slow (W)"), pair("ppt_slow"), 2, ryzenAdj},
        {QStringLiteral("STAPM (W)"), pair("stapm"), 2, ryzenAdj},
        {QStringLiteral("APU PPT (W)"), pair("apu_ppt"), 2, ryzenAdj},
        {QStringLiteral("TDC (A)"), pair("tdc")},
        {QStringLiteral("EDC (A)"), pair("edc"), 2, QStringLiteral("GNR-SMU d[64]")},
        {QStringLiteral("Tctl (°C)"), pair("tctl")},
        {tr("Hotspot (°C)"), {QStringLiteral("hotspot"), {}}, 2, gnrSingle},
    }, true);
    readout(Breakdown, true, {tr("Rail"), tr("Power (W)")}, {w}, {
        {tr("Socket"), {QStringLiteral("socket_power")}, 2, zenMaster},
        {QStringLiteral("VDDCR CPU"), {QStringLiteral("power.cpu")}, 2, gnrDual},
        {QStringLiteral("VDDCR SoC"), {QStringLiteral("power.soc")}, 2, gnrDual},
        {QStringLiteral("VDDIO / Misc"), {QStringLiteral("power.vddio")}, 2, gnrDual},
        {QStringLiteral("VDD18"), {QStringLiteral("power.vdd18")}, 2, gnrDual},
        {QStringLiteral("iGPU"), {QStringLiteral("igpu.power")}, 2, gnrSingle},
    });
    const auto rail = [](const char *field) {
        QStringList paths;
        for (const char *name : {"cpu", "soc", "misc"})
            paths.append(QStringLiteral("rails.%1.%2").arg(QLatin1String(name), QLatin1String(field)));
        return paths;
    };
    readout(Rails, true, {tr("Sensor"), QStringLiteral("CPU"), QStringLiteral("SoC"), QStringLiteral("Misc")},
            {w, w, w}, {
        {QStringLiteral("VID (V)"), rail("vid"), 3, svi3},
        {tr("Voltage (V)"), rail("voltage"), 3, svi3},
        {tr("Current (A)"), rail("current"), 2, svi3},
        {tr("Power (W)"), rail("power"), 2, svi3},
        {tr("VRM (°C)"), rail("temperature"), 2, svi3},
    });
    readout(Voltages, false, {tr("Sensor"), tr("Reading")}, {v}, {
        {QStringLiteral("VDDCR SoC (V)"), {QStringLiteral("voltages.vddcr_soc")}, 3},
        {QStringLiteral("VDD Misc (V)"), {QStringLiteral("voltages.vdd_misc")}, 3},
        {QStringLiteral("cLDO VDDP (V)"), {QStringLiteral("voltages.vddp")}, 3},
        {QStringLiteral("VDDG IOD (V)"), {QStringLiteral("voltages.vddg_iod")}, 3},
        {QStringLiteral("VDDG CCD (V)"), {QStringLiteral("voltages.vddg_ccd")}, 3},
        {tr("Core VID (V)"), {QStringLiteral("vid.current")}, 3, gnrDual},
        {tr("Peak core VID (V)"), {QStringLiteral("vid.peak")}, 3, gnrDual},
    });
    const auto clock = [](const char *key) {
        const QString base = QStringLiteral("clocks.") + QLatin1String(key);
        return QStringList{base, base + QStringLiteral("_avg")};
    };
    auto *clocks = readout(Clocks, false, {tr("Sensor"), tr("Current"), tr("Average")}, {mhz, mhz}, {
        {QStringLiteral("FCLK (MHz)"), clock("fclk"), 0},
        {QStringLiteral("UCLK (MHz)"), clock("uclk"), 0},
        {QStringLiteral("MCLK (MHz)"), clock("mclk"), 0},
        {tr("Memory (MT/s)"), clock("mclk"), 0, {}, 2},
        {QStringLiteral("UCLK / MCLK"), {"ratios.uclk_mclk", "ratios.uclk_mclk_avg"}, 3},
        {QStringLiteral("FCLK / UCLK"), {"ratios.fclk_uclk", "ratios.fclk_uclk_avg"}, 3},
        {QStringLiteral("FCLK / MCLK"), {"ratios.fclk_mclk", "ratios.fclk_mclk_avg"}, 3},
        {QStringLiteral("iGPU (MHz)"), {QStringLiteral("igpu.clock"), {}}, 0, gnrSingle},
    });
    clocks->horizontalHeaderItem(2)->setToolTip(candidateTip(zenMaster));
    clocks->item(3, 0)->setToolTip(tr("Twice MCLK: DDR transfers twice per clock."));

    int maxRows = 0;
    for (const auto &readout : std::as_const(readouts_))
        maxRows = std::max(maxRows, int(readout.lines.size()));
    const QString reserved = tr("Reserved");
    for (const auto &readout : std::as_const(readouts_)) {
        auto *view = readout.table;
        const int dataRows = view->rowCount();
        if (dataRows == maxRows) continue;
        view->setRowCount(maxRows);
        for (int row = dataRows; row < maxRows; ++row) {
            auto *label = new QTableWidgetItem(reserved);
            label->setFlags(Qt::NoItemFlags);
            view->setItem(row, 0, label);
        }
        fitTableHeight(view);
    }

    // The two CCDs are mirror cards with the same columns.
    for (int half = 0; half < int(cores_.size()); ++half) {
        QVBoxLayout *body = nullptr;
        auto *header = card(Cores, QStringLiteral("CCD %1").arg(half), true, &body);
        header->addWidget(mutedLabel(QStringLiteral("L3")));
        l3_[half] = valueLabel(QStringLiteral("115.00 °C"));
        l3_[half]->setToolTip(candidateTip(QStringLiteral("GNR-SMU d[%1]").arg(595 + half)));
        header->addWidget(l3_[half]);
        hideButton(header, Cores);
        QStringList rows;
        for (int row = 0; row < slotsPerTable; ++row) rows.append(QString::number(half * slotsPerTable + row));
        cores_[half] = table(rows, {tr("Slot"), tr("Temp (°C)"), tr("Voltage (V)"), tr("Clock (GHz)"),
                                    tr("Effective (GHz)"), QStringLiteral("C0 (%)"), QStringLiteral("CC1 (%)"),
                                    QStringLiteral("CC6 (%)"), tr("Power (W)"), tr("Cap (GHz)")},
                             {QStringLiteral("115.00"), v, v, v, QStringLiteral("100.00"), QStringLiteral("100.00"),
                              QStringLiteral("100.00"), QStringLiteral("99.999"), v}, true);
        cores_[half]->horizontalHeaderItem(3)->setToolTip(candidateTip(zenMaster));
        cores_[half]->horizontalHeaderItem(4)->setToolTip(candidateTip(zenMaster));
        cores_[half]->horizontalHeaderItem(8)->setToolTip(tr("Core power candidate (W)"));
        cores_[half]->horizontalHeaderItem(9)->setToolTip(tr("Core boost limit candidate (GHz)"));
        cores_[half]->setAccessibleName(tr("SMU slots %1–%2").arg(rows.first(), rows.last()));
        body->addWidget(cores_[half]);
        body->addStretch();
    }

    // The raw table is a separate page; see rawView().
    auto *rawLayout = new QVBoxLayout(rawView_);
    rawLayout->setContentsMargins(gap, 6, gap, 6);
    rawLayout->setSpacing(gap);
    auto *rawHeading = new QHBoxLayout;
    auto *rawTitle = new QLabel(tr("Raw PM Table"));
    rawTitle->setProperty("smuTitle", true);
    rawHeading->addWidget(rawTitle);
    if (!studio) rawHeading->addStretch();
    rawInfo_ = mutedLabel(tr("No sample yet"));
    rawInfo_->setTextFormat(Qt::PlainText);
    rawStatus_ = statusLine();
    rawRetry_ = new QPushButton(tr("Retry"));
    rawRetry_->hide();
    connect(rawRetry_, &QPushButton::clicked, this, &SmuTelemetryTab::startStream);
    if (studio) {
        auto *box = new QFrame;
        box->setProperty("smuCard", true);
        box->setLayout(rawHeading);
        rawHeading->setContentsMargins(gap, 0, gap, 0);
        box->setMinimumHeight(headingHeight);
        rawHeading->addWidget(rawStatus_, 1);
        rawHeading->addWidget(rawRetry_);
        rawHeading->addWidget(rawInfo_);
        rawLayout->addWidget(box);
    } else {
        rawHeading->addWidget(rawInfo_);
        rawLayout->addLayout(rawHeading);
        auto *rawStatusRow = new QHBoxLayout;
        rawStatusRow->addWidget(rawStatus_, 1);
        rawStatusRow->addWidget(rawRetry_);
        rawLayout->addLayout(rawStatusRow);
    }
    raw_ = new QTableWidget;
    raw_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    raw_->setAlternatingRowColors(true);
    raw_->setShowGrid(false);
    raw_->verticalHeader()->hide();
    raw_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    raw_->verticalHeader()->setMinimumSectionSize(rowHeight);
    raw_->verticalHeader()->setDefaultSectionSize(rowHeight);
    raw_->horizontalHeader()->setFixedHeight(rowHeight);
    raw_->horizontalHeader()->setMinimumSectionSize(0);
    raw_->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    raw_->setItemDelegate(new GroupEdgeDelegate(raw_));
    raw_->setToolTip(tr("Little-endian 32-bit words. Float32 shows the same bits interpreted as a float."));
    rawGroupWidth_ = QFontMetrics(numberFont()).horizontalAdvance(QStringLiteral("613 0x990 0xffffffff -3.40282347e+38"))
                     + 6 * gap;
    rawLayout->addWidget(raw_, 1);

    // The widest card sets the content width; a narrower window scrolls
    // sideways instead of raising the main window's minimum width.
    int widest = tileMinWidth_ + 2 * gap;
    for (int id = Power; id < GroupCount; ++id)
        for (auto *frame : groups_[id].cards) widest = std::max(widest, frame->minimumSizeHint().width());
    content->setMinimumWidth(widest);

    updateGroups();
    showStatus(tr("Waiting for an SMU sample…"));
}

SmuTelemetryTab::~SmuTelemetryTab() { stopStream(); }

bool SmuTelemetryTab::viewed() const { return (isVisible() || rawView_->isVisible()) && (onscreen::windowSeen(this) || !smart::silentHelperAccess()); }

void SmuTelemetryTab::showEvent(QShowEvent *event) {
    build();
    QWidget::showEvent(event);
    QTimer::singleShot(0, this, &SmuTelemetryTab::updateStream);
}

void SmuTelemetryTab::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    QTimer::singleShot(0, this, &SmuTelemetryTab::updateStream);
}

bool SmuTelemetryTab::eventFilter(QObject *watched, QEvent *event) {
    if (watched == rawView_) {
        if (event->type() == QEvent::Show) {
            build();
            reflowRaw();
            renderRaw();
        }
        if (event->type() == QEvent::Show || event->type() == QEvent::Hide)
            QTimer::singleShot(0, this, &SmuTelemetryTab::updateStream);
        if (event->type() == QEvent::Resize && built_) reflowRaw();
    }
    return QWidget::eventFilter(watched, event);
}

// Switching between the two pages hides one and shows the other; deciding
// after both events keeps the stream running across the switch.
void SmuTelemetryTab::updateStream() {
    if (!built_) return;  // neither page has been shown yet
    if (viewed()) {
        if (closing_) showStatus(tr("Waiting for an SMU sample…"));
        startStream();
    } else {
        stopStream();
        showStatus(tr("SMU telemetry paused."));
    }
}

void SmuTelemetryTab::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    if (built_) reflow();  // a resize before the first show comes before build()
}

void SmuTelemetryTab::reflow() {
    // Plan for the width left beside a scroll bar, so a scroll bar appearing
    // or not never changes the plan.
    const int width = std::max(scroll_->width() - style()->pixelMetric(QStyle::PM_ScrollBarExtent),
                               cardRows_->parentWidget()->minimumWidth());
    const int columns = tileFrames_.isEmpty() ? tileColumns_ : smulayout::tileColumns(int(tileFrames_.size()), tileMinWidth_, width - 2 * gap - 2, gap);
    if (columns != tileColumns_) {
        tileColumns_ = columns;
        for (auto *frame : tileFrames_) tileGrid_->removeWidget(frame);
        for (int i = 0; i < int(tileFrames_.size()); ++i) {
            tileGrid_->addWidget(tileFrames_[i], i / columns, i % columns);
            tileGrid_->setColumnStretch(i, i < columns ? 1 : 0);
        }
    }

    const auto visible = [this](GroupId id) { return groups_[id].check->isChecked(); };
    // Rows of `cards` from the planner; `used` grows by their height.
    const auto plan = [&](const QList<QWidget *> &cards, int height, int &used) {
        QList<smulayout::Card> sizes;
        for (auto *frame : cards) sizes.append({frame->minimumSizeHint().width(), frame->sizeHint().height()});
        QList<QList<QWidget *>> rows;
        for (const auto &ids : smulayout::rows(sizes, width, gap, height)) {
            QList<QWidget *> row;
            int tallest = 0;
            for (int i : ids) {
                row.append(cards[i]);
                tallest = std::max(tallest, sizes[i].height);
            }
            rows.append(row);
            used += tallest + gap;
        }
        return rows;
    };
    // The overview leads and the CCD pair closes; the sensor cards share the
    // height left between them.
    int used = 0;
    const auto overview = visible(Overview) ? plan(groups_[Overview].cards, QWIDGETSIZE_MAX, used)
                                            : QList<QList<QWidget *>>{};
    const auto cores = visible(Cores) ? plan(groups_[Cores].cards, QWIDGETSIZE_MAX, used)
                                      : QList<QList<QWidget *>>{};
    QList<QWidget *> cards;
    for (int id = Power; id < Cores; ++id)
        if (visible(GroupId(id))) cards.append(groups_[id].cards);
    const auto rows = overview + plan(cards, scroll_->height() - used, used) + cores;

    if (rows != layoutRows_) {
        layoutRows_ = rows;
        while (auto *item = cardRows_->takeAt(0)) delete item;
        for (const auto &widgets : rows) {
            auto *row = new QHBoxLayout;
            row->setSpacing(gap);
            for (auto *frame : widgets) row->addWidget(frame, 1);
            cardRows_->addLayout(row);
        }
    }
    cardRows_->parentWidget()->layout()->activate();
}

void SmuTelemetryTab::reflowRaw() {
    const int width = raw_->width() - 2 * raw_->frameWidth() - style()->pixelMetric(QStyle::PM_ScrollBarExtent);
    const int groups = std::clamp(width / rawGroupWidth_, 1, maxRawGroups);
    if (groups != rawGroups_) {
        rawGroups_ = groups;
        const int rows = (rawWords + groups - 1) / groups;
        raw_->clear();
        raw_->setColumnCount(groups * rawColumns);
        raw_->setRowCount(rows);
        QStringList labels;
        for (int group = 0; group < groups; ++group)
            labels << QStringLiteral("#") << tr("Offset") << tr("Raw hex") << QStringLiteral("Float32");
        raw_->setHorizontalHeaderLabels(labels);
        const QFont mono = numberFont();
        for (int word = 0; word < rows * groups; ++word) {
            const int row = word % rows, column = word / rows * rawColumns;
            for (int field = 0; field < rawColumns; ++field) {
                auto *item = new QTableWidgetItem;
                item->setFont(mono);
                item->setTextAlignment(field == 0 ? Qt::AlignCenter
                                       : (field == 1 ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter);
                if (word < rawWords && field == 0) item->setText(QString::number(word));
                if (word < rawWords && field == 1) item->setText(QStringLiteral("0x%1").arg(word * 4, 3, 16, QLatin1Char('0')));
                raw_->setItem(row, column + field, item);
            }
        }
        for (int column = 0; column < raw_->columnCount(); ++column)
            raw_->horizontalHeaderItem(column)->setTextAlignment(column % rawColumns == 0 ? Qt::AlignCenter
                : (column % rawColumns == 1 ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter);
        renderRaw();
    }
    // Equal groups across the width: index, offset, hex and float in 2:3:4:5.
    const int group = std::max(width / groups, rawGroupWidth_);
    const int parts[rawColumns] = {2, 3, 4, 5};
    for (int column = 0; column < raw_->columnCount(); ++column) {
        const int field = column % rawColumns;
        raw_->horizontalHeader()->resizeSection(column, field == rawColumns - 1
            ? group - group * 9 / 14 : group * parts[field] / 14);
    }
}

void SmuTelemetryTab::updateGroups() {
    for (const auto &group : groups_)
        for (auto *frame : group.cards) frame->setVisible(group.check->isChecked());
    refreshStatus();
    reflow();
    render();
}

void SmuTelemetryTab::saveGroups() const {
    auto prefs = settings();
    QStringList hidden;
    const bool keep = theme::experimentalEnabled() && prefs.value(hiddenKey).toStringList().contains(groupKeys[Overview]);
    for (int i = 0; i < GroupCount; ++i)  // Classic's choice for the overview stays
        if (!groups_[i].check->isChecked() || (keep && i == Overview)) hidden.append(groupKeys[i]);
    if (hidden.isEmpty()) prefs.remove(hiddenKey);
    else prefs.setValue(hiddenKey, hidden);
    prefs.remove(collapsedKey);
    prefs.remove(legacyHiddenKey);
    prefs.remove(legacyFoldedKey);
}

void SmuTelemetryTab::startStream() {
    if (stream_ || !viewed()) return;
    const QString launcher = privileged::pkexecPath();
    const QString helper = privileged::helperPath(QStringLiteral("ryzen-co-helper"));
    if (simulationguard::active.load() || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) {
        showStatus(tr("Live SMU telemetry is disabled in this session."));
        return;
    }
    if (launcher.isEmpty() || !QFileInfo(helper).isExecutable()) {
        showStatus(tr("pkexec or ryzen-co-helper is unavailable."));
        retry_->show();
        rawRetry_->show();
        return;
    }
    retry_->hide();
    rawRetry_->hide();
    showStatus(tr("Waiting for an SMU sample…"));
    renew_ = false;
    helperError_.clear();

    // The root helper can outlive this widget. Stdin EOF ends sampling.
    auto *process = new QProcess(QCoreApplication::instance());
    consolelog::watch(process);
    stream_ = process;
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] {
        while (process->canReadLine()) {
            const auto reply = QJsonDocument::fromJson(process->readLine(64 * 1024)).object();
            if (closing_ || pause_->skip()) continue;
            if (reply.value("stream_end").toBool()) {
                renew_ = reply.value("renew").toBool();
            } else if (reply.value("pm").isObject()) {
                helperError_.clear();
                showSample(reply.value("pm").toObject());
            } else {
                const auto error = reply.value("error").toString();
                if (error.startsWith(QLatin1String("unknown op"))) {
                    helperError_ = tr("The installed Ryzen helper does not support SMU telemetry.");
                } else if (error.isEmpty()) {
                    helperError_ = tr("Invalid SMU telemetry response.");
                } else {
                    helperError_ = tr("SMU telemetry is unavailable. %1").arg(error);
                }
                showStatus(helperError_);
            }
        }
        if (process->bytesAvailable() > 64 * 1024) process->readAll();
    });
    connect(process, &QProcess::finished, this, [this, process](int code, QProcess::ExitStatus exit) {
        QString reason;
        if (exit == QProcess::CrashExit) reason = tr("The Ryzen helper stopped unexpectedly.");
        else if (code == 126) reason = tr("Authorization was dismissed.");
        else if (code == 127) reason = tr("Polkit did not authorize SMU telemetry.");
        else reason = tr("SMU telemetry stream ended (exit code %1).").arg(code);
        streamFinished(process, reason);
    });
    connect(process, &QProcess::finished, process, &QObject::deleteLater);
    connect(process, &QProcess::errorOccurred, process, [process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) process->deleteLater();
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            streamFinished(process, tr("Could not start the Ryzen helper. %1").arg(process->errorString()));
        }
    });
    process->start(launcher, {helper});
    process->write("{\"op\":\"pm_telemetry_stream\"}\n");
}

void SmuTelemetryTab::stopStream() {
    freshness_->stop();
    if (!stream_) return;
    closing_ = true;
    stream_->closeWriteChannel();
    if (stream_->state() == QProcess::Starting) stream_->kill();
}

void SmuTelemetryTab::streamFinished(QProcess *process, const QString &reason) {
    if (stream_ != process) return;
    stream_ = nullptr;
    const bool restart = closing_ || renew_;
    closing_ = false;
    if (!viewed()) return;
    if (restart) {
        startStream();
        return;
    }
    showStatus(helperError_.isEmpty() ? reason : helperError_);
    retry_->show();
    rawRetry_->show();
}

void SmuTelemetryTab::showStatus(const QString &message) {
    if (!message.isEmpty()) {
        freshness_->stop();
        Q_EMIT limitsRead({});
    }
    sampleStatus_ = message;
    refreshStatus();
}

void SmuTelemetryTab::refreshStatus() {
    const bool showOverview = groups_[Overview].check->isChecked();
    const bool live = sampleMs_ && sampleStatus_.isEmpty();
    const auto sampleTime = QDateTime::fromMSecsSinceEpoch(sampleMs_);
    QString text = sampleStatus_;
    if (!text.isEmpty() && sampleMs_) {
        const QString time = QLocale().toString(sampleTime.date(), QLocale::ShortFormat)
                             + QLatin1Char(' ') + sampleTime.time().toString(QStringLiteral("HH:mm:ss"));
        text += QStringLiteral(" · ") + tr("Stale sample from %1 (PM table %2)").arg(time, sampleVersion_);
        if (currentVersion_ != sampleVersion_ && currentVersion_ != dash)
            text += QStringLiteral(" · ") + tr("Failed read: PM table %1").arg(currentVersion_);
    }
    for (auto *label : {status_, rawStatus_}) {
        label->setVisible(!text.isEmpty());
        label->setText(text);
    }
    // Beside the values of the last sample stands its own version, not that of a failed read since.
    const QString version = sampleMs_ ? sampleVersion_ : currentVersion_.isEmpty() ? dash : currentVersion_;
    rawInfo_->setText(sampleMs_ ? tr("PM table %1 · %2 bytes · %3").arg(version, QLocale().toString(rawWords * 4),
                                      sampleTime.time().toString(QStringLiteral("HH:mm:ss")))
                                : tr("No sample yet"));
    if (showOverview) {
        live_->setVisible(live);
        version_->setText(tr("PM table version %1").arg(version));
        timestamp_->setText(sampleMs_ ? sampleTime.time().toString(QStringLiteral("HH:mm:ss")) : dash);
        timestamp_->setToolTip(sampleMs_
            ? tr("Sample at %1").arg(QLocale().toString(sampleTime, QLocale::ShortFormat)) : tr("No sample yet"));
    }
}

void SmuTelemetryTab::showSample(const QJsonObject &sample) {
    currentVersion_ = sample.value("version").toString(dash);
    const auto error = sample.value("error").toString();
    if (!error.isEmpty()) {
        const QString source = sample.value("source").toString();
        const QString bytes = QLocale().toString(sample.value("bytes").toInteger());
        if (error == "missing_driver") showStatus(tr("The ryzen_smu driver was not found."));
        else if (error == "missing_file") showStatus(tr("The driver does not expose %1.").arg(source));
        else if (error == "permission") showStatus(tr("Permission denied reading %1.").arg(source));
        else if (error == "stale_read") showStatus(tr("The PM table changed during reading. Waiting for the next sample."));
        else if (error == "version_size") showStatus(tr("Read %1 bytes for the PM table version. Expected 4.").arg(bytes));
        else if (error == "unsupported_version") showStatus(tr("Unsupported PM table version. Expected 0x00621202."));
        else if (error == "table_size") showStatus(tr("Read %1 bytes for the PM table. Expected 2452.").arg(bytes));
        else showStatus(tr("Could not read %1. %2").arg(source, sample.value("detail").toString()));
        return;
    }
    const auto cores = sample.value("cores").toArray();
    const auto stamp = sample.value("sample_ms").toInteger();
    if (cores.size() != slotsPerTable * int(cores_.size()) || stamp <= 0) {
        showStatus(tr("Invalid SMU telemetry response."));
        return;
    }

    lastSample_ = sample;
    sampleMs_ = stamp;
    sampleVersion_ = currentVersion_;
    showStatus();
    render();
    renderRaw();
    QJsonArray limits;
    const struct { const char *name, *key, *unit; } known[] = {
        {"PPT", "ppt_fast", "W"}, {"TDC", "tdc", "A"}, {"EDC", "edc", "A"}, {"THM", "tctl", "°C"},
    };
    for (const auto &entry : known) {
        const auto pair = lookup(sample, QStringLiteral("limits.") + QLatin1String(entry.key)).toObject();
        const double value = pair.value("value").toDouble(-1), limit = pair.value("limit").toDouble();
        if (value < 0 || limit <= 0) continue;
        limits.append(QJsonObject{{"name", QLatin1String(entry.name)}, {"unit", QString::fromUtf8(entry.unit)},
                                  {"value", value}, {"limit", limit}, {"pct", value / limit * 100}});
    }
    Q_EMIT limitsRead(limits);
    freshness_->start();
}

void SmuTelemetryTab::render() {
    auto sample = lastSample_;
    QJsonObject ratios;
    for (const auto *suffix : {"", "_avg"}) {
        const auto mclk = lookup(sample, QStringLiteral("clocks.mclk") + suffix);
        if (!mclk.isDouble() || mclk.toDouble() <= 0) continue;
        const auto uclk = lookup(sample, QStringLiteral("clocks.uclk") + suffix);
        const auto fclk = lookup(sample, QStringLiteral("clocks.fclk") + suffix);
        if (uclk.toDouble() > 0 && fclk.toDouble() > 0)
            ratios.insert(QStringLiteral("fclk_uclk") + suffix, fclk.toDouble() / uclk.toDouble());
        for (const auto *clockName : {"uclk", "fclk"}) {
            const auto value = lookup(sample, QStringLiteral("clocks.") + clockName + suffix);
            if (value.isDouble() && value.toDouble() > 0)
                ratios.insert(QString::fromLatin1(clockName) + "_mclk" + suffix, value.toDouble() / mclk.toDouble());
        }
    }
    sample.insert(QStringLiteral("ratios"), ratios);
    const auto shown = [this](GroupId id) { return groups_[id].check->isChecked(); };
    if (shown(Overview)) {
        for (const auto &tile : tiles_)
            tile.value->setText(display(lookup(sample, tile.path), tile.decimals, tile.unit));
        if (!tiles_.isEmpty()) tiles_[1].value->setToolTip(tr("PPT Fast limit %1").arg(
            display(lookup(sample, QStringLiteral("limits.ppt_fast.limit")), 2, QStringLiteral("W"))));
    }
    for (const auto &readout : readouts_) {
        if (!shown(readout.group)) continue;
        for (int row = 0; row < readout.lines.size(); ++row) {
            const auto &line = readout.lines[row];
            for (int column = 0; column < line.paths.size(); ++column) {
                const auto value = line.paths[column].isEmpty() ? QJsonValue() : lookup(sample, line.paths[column]);
                readout.table->item(row, column + 1)->setText(display(value, line.decimals, {}, line.scale));
            }
            if (!readout.limitBars) continue;
            const auto reading = lookup(sample, line.paths[0]);
            const auto limit = line.paths[1].isEmpty() ? QJsonValue() : lookup(sample, line.paths[1]);
            const bool hasRatio = reading.isDouble() && limit.isDouble() && limit.toDouble() > 0;
            const double ratio = hasRatio ? reading.toDouble() / limit.toDouble() : 0.0;
            auto *item = readout.table->item(row, 1);
            item->setData(usageRole, hasRatio ? QVariant(ratio) : QVariant());
            QString tooltip = line.source.isEmpty() ? QString() : candidateTip(line.source);
            if (hasRatio) {
                if (!tooltip.isEmpty()) tooltip += QStringLiteral(" · ");
                tooltip += tr("%1% of limit").arg(QLocale().toString(ratio * 100, 'f', 1));
            }
            item->setToolTip(tooltip);
        }
    }
    if (shown(Cores)) {
        const auto cores = sample.value("cores").toArray();
        const char *const fields[] = {"temperature", "voltage", "clock", "effective_clock", "c0", "cc1", "cc6",
                                      "power", "boost_limit"};
        const int decimals[] = {2, 3, 3, 3, 2, 2, 2, 3, 3};
        for (int slot = 0; slot < slotsPerTable * int(cores_.size()); ++slot) {
            const auto core = cores.at(slot).toObject();
            auto *view = cores_[slot / slotsPerTable];
            for (int i = 0; i < int(std::size(fields)); ++i)
                view->item(slot % slotsPerTable, i + 1)->setText(display(core.value(QLatin1String(fields[i])), decimals[i]));
        }
        l3_[0]->setText(display(sample.value("ccd0_l3"), 2, QStringLiteral("°C")));
        l3_[1]->setText(display(sample.value("ccd1_l3"), 2, QStringLiteral("°C")));
    }
}

void SmuTelemetryTab::renderRaw() {
    if (!rawView_->isVisible() || !rawGroups_) return;
    const auto words = lastSample_.value("raw_words").toArray();
    const bool hasWords = words.size() == rawWords;
    if (!lastSample_.isEmpty() && !hasWords)
        rawInfo_->setText(tr("The installed Ryzen helper does not report raw PM table words."));
    const int rows = raw_->rowCount();
    for (int i = 0; i < rawWords; ++i) {
        const int row = i % rows, column = i / rows * rawColumns;
        const auto bits = static_cast<quint32>(words.at(i).toInteger());
        const float value = std::bit_cast<float>(bits);
        raw_->item(row, column)->setForeground(QColor(theme::MUTED));  // follows a theme change
        auto *hex = raw_->item(row, column + 2);
        auto *number = raw_->item(row, column + 3);
        hex->setText(hasWords ? QStringLiteral("0x%1").arg(bits, 8, 16, QLatin1Char('0')) : dash);
        number->setText(hasWords && std::isfinite(value) ? QString::number(value, 'g', 9) : dash);
        // Zero words are the bulk of the table; muting them makes populated fields stand out.
        const QColor color(hasWords && bits ? theme::FG : theme::MUTED);
        hex->setForeground(color);
        number->setForeground(color);
    }
}
