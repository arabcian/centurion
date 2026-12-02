#include "smutelemetrytab.h"

#include "consolelog.h"
#include "privileged.h"
#include "simulationguard.h"
#include "sysinfo.h"
#include "theme.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDateTime>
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
const QStringList groupKeys{QStringLiteral("overview"), QStringLiteral("power"), QStringLiteral("clocks"),
                            QStringLiteral("rails"), QStringLiteral("cores"), QStringLiteral("raw")};
const QStringList defaultCollapsed{QStringLiteral("raw")};
const auto hiddenKey = QStringLiteral("ryzen/smu_telemetry/hidden_groups");
const auto collapsedKey = QStringLiteral("ryzen/smu_telemetry/collapsed_groups");
const auto legacyHiddenKey = QStringLiteral("smu_telemetry/hidden");
const auto legacyFoldedKey = QStringLiteral("smu_telemetry/folded");
constexpr int gap = 6;
constexpr int rowHeight = 19;
constexpr int slotsPerTable = 8;
constexpr int rawWords = 0x994 / 4;
constexpr int usageRole = Qt::UserRole;

QSettings settings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"),
                     QStringLiteral("gui"));
}

QFont numberFont() {
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPixelSize(11);
    return font;
}

QString display(const QJsonValue &value, int decimals, const QString &unit = {}) {
    if (!value.isDouble()) return dash;
    const QString number = QLocale().toString(value.toDouble(), 'f', decimals);
    return unit.isEmpty() ? number : number + QLatin1Char(' ') + unit;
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

QTableWidget *table(QVBoxLayout *layout, const QStringList &rows, const QStringList &columns,
                    const QStringList &numericExamples) {
    auto *view = new QTableWidget(rows.size(), columns.size(), layout->parentWidget());
    view->ensurePolished();
    view->setHorizontalHeaderLabels(columns);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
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
    header->setSectionResizeMode(0, QHeaderView::Stretch);
    QFont labelFont = view->font();
    labelFont.setPixelSize(11);
    const QFontMetrics labels(labelFont);
    labelFont.setBold(true);
    const QFontMetrics headings(labelFont);
    const QFont mono = numberFont();
    const QFontMetrics numbers(mono);
    int width = headings.horizontalAdvance(columns.first()) + 12;
    for (const auto &row : rows) width = std::max(width, labels.horizontalAdvance(row) + 12);
    for (int column = 1; column < columns.size(); ++column) {
        const int columnWidth = std::max(headings.horizontalAdvance(columns[column]),
                                         numbers.horizontalAdvance(numericExamples[column - 1])) + 10;
        header->resizeSection(column, columnWidth);
        view->horizontalHeaderItem(column)->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        width += columnWidth;
    }
    view->horizontalHeaderItem(0)->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    view->setMinimumWidth(width + 2 * view->frameWidth());
    view->setFixedHeight(rowHeight * (rows.size() + 1) + 2 * view->frameWidth());
    for (int row = 0; row < rows.size(); ++row) {
        view->setItem(row, 0, new QTableWidgetItem(rows[row]));
        for (int column = 1; column < columns.size(); ++column) {
            auto *item = new QTableWidgetItem(dash);
            item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            item->setFont(mono);
            view->setItem(row, column, item);
        }
    }
    layout->addWidget(view);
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
} // namespace

SmuTelemetryTab::SmuTelemetryTab(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("smuTelemetry"));
    theme::setLiveSheet(this, [] {
        return QStringLiteral(R"(
            QWidget#smuTelemetry QLabel, QWidget#smuTelemetry QCheckBox,
            QWidget#smuTelemetry QToolButton, QWidget#smuTelemetry QPushButton,
            QWidget#smuTelemetry QTableWidget { font-size: 11px; }
            QWidget#smuTelemetry QLabel[smuTitle="true"] { font-size: 12px; font-weight: 600; }
            QWidget#smuTelemetry QFrame[smuCard="true"] {
                background: %1; border: 1px solid %2; border-radius: 6px;
            }
            QWidget#smuTelemetry QToolButton, QWidget#smuTelemetry QPushButton { padding: 0 4px; }
            QWidget#smuTelemetry QToolButton[smuControl="true"] { padding: 0; }
            QWidget#smuTelemetry QTableView { padding: 0; }
            QWidget#smuTelemetry QTableView::item { padding: 0 3px; }
            QWidget#smuTelemetry QHeaderView::section { font-size: 11px; padding: 0 3px; }
            QFrame#smuLiveIndicator { background: %3; border-radius: 3px; }
        )").arg(theme::BG1, theme::BORDER_SOFT, theme::OK);
    });

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(gap);

    auto *heading = new QHBoxLayout;
    auto *title = new QLabel(tr("SMU Telemetry"));
    title->setProperty("smuTitle", true);
    heading->addWidget(title);
    heading->addStretch();
    auto *groupButton = new QToolButton;
    groupButton->setText(tr("Groups"));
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
    heading->addWidget(groupButton);
    root->addLayout(heading);

    auto *statusRow = new QHBoxLayout;
    status_ = new QLabel;
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    statusRow->addWidget(status_, 1);
    retry_ = new QPushButton(tr("Retry"));
    retry_->hide();
    connect(retry_, &QPushButton::clicked, this, &SmuTelemetryTab::startStream);
    statusRow->addWidget(retry_);
    root->addLayout(statusRow);

    const QStringList titles{tr("Overview"), tr("Power and Limits"), tr("Clocks and Voltages"),
                             tr("Supply Rails"), tr("Cores"), tr("Raw PM Table")};
    const auto prefs = settings();
    const auto hidden = prefs.value(hiddenKey, prefs.value(legacyHiddenKey)).toStringList();
    const auto collapsed = prefs.value(collapsedKey,
        prefs.value(legacyFoldedKey).toStringList() + defaultCollapsed).toStringList();
    for (int i = 0; i < GroupCount; ++i) {
        auto *card = new QFrame;
        card->setProperty("smuCard", true);
        auto *layout = new QVBoxLayout(card);
        layout->setContentsMargins(gap, 3, gap, 4);
        layout->setSpacing(2);
        auto *header = new QHBoxLayout;
        header->setSpacing(3);
        auto *label = new QLabel(titles[i]);
        label->setProperty("smuTitle", true);
        header->addWidget(label);
        if (i == Rails || i == Cores) {
            auto *candidate = new QLabel(tr("candidate"));
            candidate->setProperty("role", "muted");
            candidate->setToolTip(tr("Candidate mapping"));
            header->addWidget(candidate);
        }
        header->addStretch();
        const auto control = [header] {
            auto *button = new QToolButton;
            button->setProperty("smuControl", true);
            button->setFixedSize(19, 19);
            button->setFocusPolicy(Qt::StrongFocus);
            header->addWidget(button);
            return button;
        };
        auto *disclosure = control();
        disclosure->setCheckable(true);
        disclosure->setChecked(collapsed.contains(groupKeys[i]));
        auto *hide = control();
        hide->setText(QStringLiteral("×"));
        hide->setToolTip(tr("Hide %1").arg(titles[i]));
        hide->setAccessibleName(hide->toolTip());
        layout->addLayout(header);
        auto *body = new QWidget;
        auto *bodyLayout = new QVBoxLayout(body);
        bodyLayout->setContentsMargins(0, 0, 0, 0);
        bodyLayout->setSpacing(3);
        layout->addWidget(body);
        auto *check = new QCheckBox(titles[i], menuContent);
        check->setChecked(!hidden.contains(groupKeys[i]));
        options->addWidget(check);
        groups_[i] = {card, body, check, disclosure};
        const auto change = [this] { updateGroups(); saveGroups(); };
        connect(check, &QCheckBox::toggled, this, change);
        connect(disclosure, &QToolButton::toggled, this, change);
        connect(hide, &QToolButton::clicked, check, [check] { check->setChecked(false); });
    }
    auto *reset = new QPushButton(tr("Reset to default"), menuContent);
    options->addWidget(reset);
    connect(reset, &QPushButton::clicked, this, [this] {
        for (int i = 0; i < GroupCount; ++i) {
            const auto &group = groups_[i];
            const QSignalBlocker check(group.check);
            const QSignalBlocker collapse(group.collapse);
            group.check->setChecked(true);
            group.collapse->setChecked(defaultCollapsed.contains(groupKeys[i]));
        }
        updateGroups();
        saveGroups();
    });

    root->addWidget(groups_[Overview].card);
    const auto body = [this](GroupId id) {
        return static_cast<QVBoxLayout *>(groups_[id].body->layout());
    };
    overviewLayout_ = new QHBoxLayout;
    overviewLayout_->setSpacing(gap);
    body(Overview)->addLayout(overviewLayout_);
    auto *overviewMeta = new QWidget;
    auto *meta = new QHBoxLayout(overviewMeta);
    meta->setContentsMargins(0, 0, 0, 0);
    meta->setSpacing(gap);
    const QString cpu = sysinfo::cpuModel().value_or(tr("Unknown CPU model"));
    meta->addWidget(new CpuNameLabel(cpu), 1);
    QFont uiFont = font();
    uiFont.setPixelSize(11);
    const int versionWidth = QFontMetrics(uiFont).horizontalAdvance(
        tr("PM table version %1").arg(QStringLiteral("0x00621202")));
    version_ = new QLabel;
    version_->setTextFormat(Qt::PlainText);
    version_->setMinimumWidth(versionWidth);
    version_->setProperty("role", "muted");
    meta->addWidget(version_);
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
    meta->addWidget(live_);
    timestamp_ = valueLabel(QStringLiteral("23:59:59"));
    meta->addWidget(timestamp_);
    overviewLayout_->addWidget(overviewMeta, 1);
    auto *overviewReadings = new QWidget;
    readings_ = new QGridLayout(overviewReadings);
    readings_->setContentsMargins(0, 0, 0, 0);
    readings_->setSpacing(gap);
    const QStringList summaryNames{QStringLiteral("Tctl"), QStringLiteral("PPT"),
                                   QStringLiteral("FCLK"), QStringLiteral("UCLK"), QStringLiteral("MCLK")};
    const QStringList summaryWidths{QStringLiteral("115.00 °C"), QStringLiteral("500.00 W"),
                                    QStringLiteral("9,999 MHz")};
    for (int i = 0; i < int(summary_.size()); ++i) {
        auto *field = new QWidget;
        auto *pair = new QHBoxLayout(field);
        pair->setContentsMargins(0, 0, 0, 0);
        pair->setSpacing(2);
        auto *name = new QLabel(summaryNames[i]);
        name->setProperty("role", "muted");
        pair->addWidget(name);
        summary_[i] = valueLabel(summaryWidths[std::min(i, 2)]);
        summary_[i]->setAccessibleName(summaryNames[i]);
        pair->addWidget(summary_[i]);
        summaryFields_[i] = field;
        readings_->addWidget(field, 0, i);
        summaryWidth_ += QFontMetrics(uiFont).horizontalAdvance(summaryNames[i])
                         + summary_[i]->width() + gap + 2;
    }
    overviewReadings->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    overviewLayout_->addWidget(overviewReadings);

    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *content = new QWidget;
    auto *stack = new QVBoxLayout(content);
    stack->setContentsMargins(0, 0, 0, 0);
    stack->setSizeConstraint(QLayout::SetMinimumSize);
    cardRows_ = new QVBoxLayout;
    cardRows_->setSpacing(gap);
    for (int i = Power; i < GroupCount; ++i) groups_[i].card->setParent(content);
    stack->addLayout(cardRows_);
    stack->addStretch();
    scroll->setWidget(content);
    root->addWidget(scroll, 1);

    power_ = table(body(Power), {QStringLiteral("PPT Fast (W)"), QStringLiteral("PPT Slow (W)"),
                                 QStringLiteral("STAPM (W)"), QStringLiteral("TDC (A)"),
                                 QStringLiteral("EDC (A)"), QStringLiteral("Tctl (°C)"),
                                 tr("Socket power (W)")}, {tr("Sensor"), tr("Reading"), tr("Limit")},
                   {QStringLiteral("999.99"), QStringLiteral("999.99")});
    power_->setItemDelegateForColumn(1, new LimitDelegate(power_));
    for (int row : {1, 2, 6}) power_->item(row, 0)->setToolTip(tr("Candidate mapping"));
    power_->item(4, 0)->setToolTip(tr("EDC (candidate reading)"));
    power_->item(6, 1)->setToolTip(tr("Candidate mapping"));

    clocks_ = table(body(Clocks), {QStringLiteral("FCLK (MHz)"), QStringLiteral("UCLK (MHz)"),
                    QStringLiteral("MCLK (MHz)"), QStringLiteral("VDDCR SoC (V)"),
                    QStringLiteral("VDD Misc (V)"), QStringLiteral("cLDO VDDP (V)"),
                    QStringLiteral("VDDG IOD (V)"), QStringLiteral("VDDG CCD (V)")},
                    {tr("Sensor"), tr("Reading")}, {QStringLiteral("99999")});

    rails_ = table(body(Rails), {tr("Requested VID (V)"), tr("Measured voltage (V)"),
                   tr("Current (A)"), tr("Power (W)"), tr("VRM (°C)")},
                   {tr("Sensor"), QStringLiteral("CPU"), QStringLiteral("SoC"), QStringLiteral("Misc")},
                   {QStringLiteral("999.99"), QStringLiteral("999.99"), QStringLiteral("999.99")});

    auto *l3Row = new QHBoxLayout;
    l3Row->setSpacing(gap);
    for (int i = 0; i < int(l3_.size()); ++i) {
        l3Row->addWidget(new QLabel(QStringLiteral("CCD%1 L3").arg(i)));
        l3_[i] = valueLabel(QStringLiteral("115.00 °C"));
        l3Row->addWidget(l3_[i]);
    }
    l3Row->addStretch();
    body(Cores)->addLayout(l3Row);

    coreLayout_ = new QVBoxLayout;
    coreLayout_->setSpacing(gap);
    body(Cores)->addLayout(coreLayout_);
    for (int half = 0; half < int(cores_.size()); ++half) {
        QStringList rows;
        for (int row = 0; row < slotsPerTable; ++row)
            rows.append(QString::number(half * slotsPerTable + row));
        auto *column = new QWidget;
        coreLayout_->addWidget(column, 1);
        auto *layout = new QVBoxLayout(column);
        layout->setContentsMargins(0, 0, 0, 0);
        cores_[half] = table(layout, rows, {tr("Slot"), tr("Temp (°C)"), tr("Voltage (V)"),
                             QStringLiteral("C0 (%)"), QStringLiteral("CC1 (%)"), QStringLiteral("CC6 (%)"),
                             tr("Pwr (W)"), tr("Cap (GHz)")},
                             {QStringLiteral("115.00"), QStringLiteral("1.999"), QStringLiteral("100.00"),
                              QStringLiteral("100.00"), QStringLiteral("100.00"), QStringLiteral("99.999"),
                              QStringLiteral("9.999")});
        cores_[half]->horizontalHeaderItem(6)->setToolTip(tr("Core power candidate (W)"));
        cores_[half]->horizontalHeaderItem(7)->setToolTip(tr("Core boost limit candidate (GHz)"));
        cores_[half]->setAccessibleName(tr("SMU slots %1–%2").arg(rows.first(), rows.last()));
    }

    rawNote_ = new QLabel(tr("No sample yet"));
    rawNote_->setWordWrap(true);
    rawNote_->setProperty("role", "muted");
    body(Raw)->addWidget(rawNote_);
    QStringList offsets;
    for (int i = 0; i < rawWords; ++i)
        offsets.append(QStringLiteral("0x%1").arg(i * 4, 3, 16, QLatin1Char('0')));
    raw_ = table(body(Raw), offsets, {tr("Byte offset"), tr("Raw hex"), QStringLiteral("Float32")},
                 {QStringLiteral("0xffffffff"), QStringLiteral("-3.40282347e+38")});
    raw_->hide();

    setMinimumWidth(cores_[0]->minimumWidth() + 2 * gap + root->contentsMargins().left()
                    + root->contentsMargins().right() + style()->pixelMetric(QStyle::PM_ScrollBarExtent));

    freshness_ = new QTimer(this);
    freshness_->setSingleShot(true);
    freshness_->setInterval(3500);
    connect(freshness_, &QTimer::timeout, this, [this] { showStatus(tr("No new SMU sample received.")); });
    updateGroups();
    showStatus(tr("Waiting for an SMU sample…"));
}
SmuTelemetryTab::~SmuTelemetryTab() { stopStream(); }

void SmuTelemetryTab::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (closing_) showStatus(tr("Waiting for an SMU sample…"));
    startStream();
}

void SmuTelemetryTab::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    stopStream();
    showStatus(tr("SMU telemetry paused."));
}

void SmuTelemetryTab::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    reflow();
}

void SmuTelemetryTab::reflow() {
    const int available = width() - 16 - style()->pixelMetric(QStyle::PM_ScrollBarExtent);
    overviewLayout_->setDirection(available >= summaryWidth_ + 380
                                      ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    const int summaryColumns = available >= summaryWidth_ + 12 ? 5 : 3;
    if (summaryColumns_ != summaryColumns) {
        summaryColumns_ = summaryColumns;
        for (int i = 0; i < int(summaryFields_.size()); ++i) {
            readings_->removeWidget(summaryFields_[i]);
            readings_->addWidget(summaryFields_[i], i / summaryColumns_, i % summaryColumns_);
        }
    }

    const int corePairWidth = 2 * cores_[0]->minimumWidth() + 3 * gap;
    QList<QList<GroupId>> rows;
    int used = 0;
    for (int index = Power; index < Raw; ++index) {
        const auto id = static_cast<GroupId>(index);
        const auto &group = groups_[id];
        if (!group.check->isChecked()) continue;
        const int cardWidth = id == Cores && !group.collapse->isChecked()
            ? corePairWidth : group.card->minimumSizeHint().width();
        if (rows.isEmpty() || used + gap + cardWidth > available) {
            rows.append(QList<GroupId>{});
            used = 0;
        }
        if (id == Cores) {
            const auto direction = available >= used + (used ? gap : 0) + corePairWidth
                ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
            if (coreLayout_->direction() != direction) {
                coreLayout_->setDirection(direction);
                group.body->updateGeometry();
                group.card->updateGeometry();
            }
        }
        rows.last().append(id);
        used += (used ? gap : 0) + cardWidth;
    }
    if (groups_[Raw].check->isChecked()) rows.append(QList<GroupId>{Raw});
    if (rows != layoutRows_) {
        layoutRows_ = rows;
        while (auto *item = cardRows_->takeAt(0)) delete item;
        for (const auto &ids : rows) {
            auto *row = new QHBoxLayout;
            row->setSpacing(gap);
            for (GroupId id : ids) row->addWidget(groups_[id].card, 1, Qt::AlignTop);
            cardRows_->addLayout(row);
        }
    }
    cardRows_->parentWidget()->layout()->activate();
}

void SmuTelemetryTab::updateGroups() {
    for (int index = 0; index < GroupCount; ++index) {
        const auto &group = groups_[index];
        const bool visible = group.check->isChecked();
        const bool collapsed = group.collapse->isChecked();
        const bool reveal = visible && !collapsed && (group.card->isHidden() || group.body->isHidden());
        group.collapse->setArrowType(collapsed ? Qt::RightArrow : Qt::DownArrow);
        group.collapse->setToolTip(collapsed ? tr("Expand %1").arg(group.check->text())
                                             : tr("Collapse %1").arg(group.check->text()));
        group.collapse->setAccessibleName(group.collapse->toolTip());
        group.body->setVisible(!collapsed);
        group.card->setVisible(visible);
        if (reveal) renderGroup(static_cast<GroupId>(index));
    }
    refreshStatus();
    reflow();
}

void SmuTelemetryTab::saveGroups() const {
    auto prefs = settings();
    QStringList hidden, collapsed;
    for (int i = 0; i < GroupCount; ++i) {
        if (!groups_[i].check->isChecked()) hidden.append(groupKeys[i]);
        if (groups_[i].collapse->isChecked()) collapsed.append(groupKeys[i]);
    }
    if (hidden.isEmpty()) prefs.remove(hiddenKey);
    else prefs.setValue(hiddenKey, hidden);
    if (collapsed == defaultCollapsed) prefs.remove(collapsedKey);
    else prefs.setValue(collapsedKey, collapsed);
    prefs.remove(legacyHiddenKey);
    prefs.remove(legacyFoldedKey);
}

void SmuTelemetryTab::startStream() {
    if (stream_ || !isVisible()) return;
    const QString launcher = privileged::pkexecPath();
    const QString helper = privileged::helperPath(QStringLiteral("ryzen-co-helper"));
    if (simulationguard::active.load() || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) {
        showStatus(tr("Live SMU telemetry is disabled in this session."));
        return;
    }
    if (launcher.isEmpty() || !QFileInfo(helper).isExecutable()) {
        showStatus(tr("pkexec or ryzen-co-helper is unavailable."));
        retry_->show();
        return;
    }
    retry_->hide();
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
            if (closing_) continue;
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
    if (!isVisible()) return;
    if (restart) {
        startStream();
        return;
    }
    showStatus(helperError_.isEmpty() ? reason : helperError_);
    retry_->show();
}

void SmuTelemetryTab::showStatus(const QString &message) {
    if (!message.isEmpty()) freshness_->stop();
    sampleStatus_ = message;
    refreshStatus();
}

void SmuTelemetryTab::refreshStatus() {
    const auto &overview = groups_[Overview];
    const bool showOverview = overview.check->isChecked() && !overview.collapse->isChecked();
    const bool live = sampleMs_ && sampleStatus_.isEmpty();
    const auto sampleTime = QDateTime::fromMSecsSinceEpoch(sampleMs_);
    status_->setVisible(!sampleStatus_.isEmpty());
    if (!sampleStatus_.isEmpty()) {
        QString text = sampleStatus_;
        if (sampleMs_) {
            if (showOverview) {
                const QString time = QLocale().toString(sampleTime.date(), QLocale::ShortFormat)
                                     + QLatin1Char(' ') + sampleTime.time().toString(QStringLiteral("HH:mm:ss"));
                text += QStringLiteral(" · ") + tr("Stale sample from %1 (PM table %2)").arg(time, sampleVersion_);
            } else {
                text += QStringLiteral(" · ") + tr("Last sample is stale.");
            }
        }
        status_->setText(text);
    }
    if (showOverview) {
        live_->setVisible(live);
        version_->setText(tr("PM table version %1").arg(currentVersion_.isEmpty() ? dash : currentVersion_));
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
    for (int i = Overview; i < GroupCount; ++i) renderGroup(static_cast<GroupId>(i));
    freshness_->start();
}

void SmuTelemetryTab::renderGroup(GroupId id) {
    const auto &group = groups_[id];
    if (!group.check->isChecked() || group.collapse->isChecked()) return;
    const auto &sample = lastSample_;
    switch (id) {
    case Overview: {
        const auto limits = sample.value("limits").toObject();
        const auto fast = limits.value("ppt_fast").toObject();
        summary_[0]->setText(display(limits.value("tctl").toObject().value("value"), 2, QStringLiteral("°C")));
        summary_[1]->setText(display(fast.value("value"), 2, QStringLiteral("W")));
        summary_[1]->setToolTip(tr("PPT Fast limit %1").arg(display(fast.value("limit"), 2, QStringLiteral("W"))));
        const auto clocks = sample.value("clocks").toObject();
        const char *const keys[] = {"fclk", "uclk", "mclk"};
        for (int i = 0; i < 3; ++i)
            summary_[i + 2]->setText(display(clocks.value(QLatin1String(keys[i])), 0, QStringLiteral("MHz")));
        break;
    }
    case Power: {
        const auto limits = sample.value("limits").toObject();
        const char *const keys[] = {"ppt_fast", "ppt_slow", "stapm", "tdc", "edc", "tctl"};
        for (int row = 0; row < int(std::size(keys)); ++row) {
            const auto pair = limits.value(QLatin1String(keys[row])).toObject();
            const auto reading = pair.value("value");
            const auto limit = pair.value("limit");
            auto *item = power_->item(row, 1);
            item->setText(display(reading, 2));
            power_->item(row, 2)->setText(display(limit, 2));
            const bool hasRatio = reading.isDouble() && limit.isDouble() && limit.toDouble() > 0;
            const double ratio = hasRatio ? reading.toDouble() / limit.toDouble() : 0.0;
            item->setData(usageRole, hasRatio ? QVariant(ratio) : QVariant());
            QString tooltip;
            if (row == 1 || row == 2) tooltip = tr("Candidate mapping");
            if (row == 4) tooltip = tr("EDC (candidate reading)");
            if (hasRatio) {
                if (!tooltip.isEmpty()) tooltip += QStringLiteral(" · ");
                tooltip += tr("%1% of limit").arg(QLocale().toString(ratio * 100, 'f', 1));
            }
            item->setToolTip(tooltip);
        }
        power_->item(std::size(keys), 1)->setText(display(sample.value("socket_power"), 2));
        break;
    }
    case Clocks: {
        const auto clocks = sample.value("clocks").toObject();
        const char *const clockKeys[] = {"fclk", "uclk", "mclk"};
        for (int row = 0; row < 3; ++row)
            clocks_->item(row, 1)->setText(display(clocks.value(QLatin1String(clockKeys[row])), 0));
        const auto volts = sample.value("voltages").toObject();
        const char *const voltageKeys[] = {"vddcr_soc", "vdd_misc", "vddp", "vddg_iod", "vddg_ccd"};
        for (int i = 0; i < 5; ++i)
            clocks_->item(i + 3, 1)->setText(display(volts.value(QLatin1String(voltageKeys[i])), 3));
        break;
    }
    case Rails: {
        const auto rails = sample.value("rails").toObject();
        const char *const keys[] = {"cpu", "soc", "misc"};
        const char *const fields[] = {"vid", "voltage", "current", "power", "temperature"};
        for (int column = 0; column < 3; ++column) {
            const auto rail = rails.value(QLatin1String(keys[column])).toObject();
            for (int row = 0; row < 5; ++row)
                rails_->item(row, column + 1)->setText(display(rail.value(QLatin1String(fields[row])), row < 2 ? 3 : 2));
        }
        break;
    }
    case Cores: {
        const auto cores = sample.value("cores").toArray();
        const char *const fields[] = {"temperature", "voltage", "c0", "cc1", "cc6", "power", "boost_limit"};
        for (int slot = 0; slot < cores.size(); ++slot) {
            const auto core = cores.at(slot).toObject();
            auto *view = cores_[slot / slotsPerTable];
            for (int i = 0; i < int(std::size(fields)); ++i) {
                const int decimals = i == 1 || i >= 5 ? 3 : 2;
                view->item(slot % slotsPerTable, i + 1)->setText(display(core.value(QLatin1String(fields[i])), decimals));
            }
        }
        l3_[0]->setText(display(sample.value("ccd0_l3"), 2, QStringLiteral("°C")));
        l3_[1]->setText(display(sample.value("ccd1_l3"), 2, QStringLiteral("°C")));
        break;
    }
    case Raw: {
        const auto words = sample.value("raw_words").toArray();
        const bool hasWords = words.size() == rawWords;
        raw_->setVisible(hasWords);
        if (!hasWords) {
            rawNote_->setText(sample.isEmpty() ? tr("No sample yet")
                                               : tr("The installed Ryzen helper does not report raw PM table words."));
            break;
        }
        rawNote_->setText(tr("Little-endian 32-bit words. Float32 shows the same bits interpreted as a float."));
        for (int i = 0; i < rawWords; ++i) {
            const auto bits = static_cast<quint32>(words[i].toInteger());
            const float value = std::bit_cast<float>(bits);
            raw_->item(i, 1)->setText(QStringLiteral("0x%1").arg(bits, 8, 16, QLatin1Char('0')));
            raw_->item(i, 2)->setText(std::isfinite(value) ? QString::number(value, 'g', 9) : dash);
        }
        break;
    }
    case GroupCount:
        break;
    }
}
