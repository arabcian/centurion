#include "smutelemetrytab.h"

#include "consolelog.h"
#include "privileged.h"
#include "simulationguard.h"
#include "sysinfo.h"
#include "theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QProcess>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSettings>
#include <QStandardPaths>
#include <QStyle>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <algorithm>
#include <iterator>

namespace {
const QString dash = QStringLiteral("—");
constexpr int kMinCardWidth = 330, kMaxColumns = 5;

QString iniPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
         + QStringLiteral("/centurion/gui.ini");
}

// Telemetry is read at a glance, so it is set a step below the body size. The style sheet's
// font-size wins over QWidget::setFont, so the same size is also written into cardSheet().
double smallPt() {
    QLabel probe;
    probe.ensurePolished();
    return std::max(6.0, probe.font().pointSizeF() * theme::SMALL_PT / theme::FONT_PT);
}

QFont smallFont(const QWidget *w, bool bold = false, bool fixed = false) {
    QFont font = fixed ? QFontDatabase::systemFont(QFontDatabase::FixedFont) : w->font();
    font.setPointSizeF(smallPt());
    font.setBold(bold);
    return font;
}

// A read-only table at a fixed, tight row height. Numbers are right-aligned in a fixed-pitch face
// so columns do not shift when a value changes width. Full header names go in tooltips.
QTableWidget *table(QVBoxLayout *layout, int rows, const QStringList &columns, const QStringList &tips = {}) {
    auto *view = new QTableWidget(rows, columns.size());
    view->setHorizontalHeaderLabels(columns);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setAlternatingRowColors(true);
    view->setShowGrid(false);
    view->setFont(smallFont(view));
    view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->verticalHeader()->hide();
    auto *header = view->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Stretch);
    header->setMinimumSectionSize(32);
    const int rowHeight = QFontMetrics(view->font()).height() + 5;
    header->setFixedHeight(rowHeight);
    view->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    view->verticalHeader()->setDefaultSectionSize(rowHeight);
    view->setFixedHeight(rowHeight * (rows + 1) + 2 * view->frameWidth());
    for (int column = 0; column < columns.size(); ++column) {
        const auto alignment = column == 0 ? Qt::AlignLeft : Qt::AlignRight;
        auto *head = view->horizontalHeaderItem(column);
        head->setTextAlignment(alignment | Qt::AlignVCenter);
        if (column < tips.size() && !tips.at(column).isEmpty()) head->setToolTip(tips.at(column));
    }
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns.size(); ++column) {
            auto *item = new QTableWidgetItem(dash);
            if (column) {
                item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
                item->setFont(smallFont(view, false, true));
            }
            view->setItem(row, column, item);
        }
    }
    layout->addWidget(view);
    return view;
}

// Label of a row whose offset in the PM table is a guess: italic, with a tooltip.
void candidateRow(QTableWidget *view, int row, const QString &name) {
    auto *item = view->item(row, 0);
    item->setText(name);
    auto font = item->font();
    font.setItalic(true);
    item->setFont(font);
    item->setToolTip(QObject::tr("Candidate mapping"));
}

// "Caption value" pair for the summary strip.
QLabel *addChip(QBoxLayout *row, const QString &caption) {
    auto *chip = new QWidget;
    auto *layout = new QHBoxLayout(chip);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme::GAP_XS);
    auto *name = new QLabel(caption);
    name->setProperty("role", "muted");
    layout->addWidget(name);
    auto *reading = new QLabel(dash);
    reading->setTextFormat(Qt::PlainText);
    reading->setFont(smallFont(reading, true));
    reading->setAccessibleDescription(caption);
    layout->addWidget(reading);
    layout->addStretch();
    row->addWidget(chip, 1);
    return reading;
}

QString display(const QJsonValue &value, int decimals, const QString &unit = {}) {
    if (!value.isDouble()) return dash;
    const QString number = QLocale().toString(value.toDouble(), 'f', decimals);
    return unit.isEmpty() ? number : number + QLatin1Char(' ') + unit;
}

QString pageSheet() {
    return QStringLiteral(
        "QFrame#smuCard, QFrame#smuStrip { background: %1; border: 1px solid %2; border-radius: 6px; }"
        "QFrame#smuCard QLabel#smuCardTitle { color: %5; font-weight: 700; }"
        "QFrame#smuCard QTableView { border-radius: 4px; padding: 0; }"
        "QFrame#smuCard QHeaderView::section { padding: 0 4px; }"
        "QFrame#smuCard QTableView::item { padding: 0 3px; }"
        "QToolButton#smuCardButton { border: none; background: transparent; color: %3; padding: 0 3px; }"
        "QToolButton#smuCardButton:hover { color: %4; }"
        "QFrame#smuCard QTableView, QFrame#smuCard QLabel, QFrame#smuStrip QLabel, QLabel[smu=\"small\"]"
        " { font-size: %6pt; }")
        .arg(QLatin1String(theme::BG1), QLatin1String(theme::BORDER_SOFT), QLatin1String(theme::MUTED),
             QLatin1String(theme::FG), QLatin1String(theme::FG_DIM), QString::number(smallPt(), 'f', 1));
}
} // namespace

SmuTelemetryTab::SmuTelemetryTab(QWidget *parent) : QWidget(parent) {
    const QSettings saved(iniPath(), QSettings::IniFormat);
    const auto hidden = saved.value(QStringLiteral("smu_telemetry/hidden")).toStringList();
    const auto folded = saved.value(QStringLiteral("smu_telemetry/folded")).toStringList();
    hidden_ = QSet<QString>(hidden.begin(), hidden.end());
    folded_ = QSet<QString>(folded.begin(), folded.end());

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(theme::GAP_S, theme::GAP_XS, theme::GAP_S, theme::GAP_XS);
    root->setSpacing(theme::GAP_XS);
    theme::setLiveSheet(this, pageSheet);

    // Row 1: CPU, PM table version, live state and the group menu. Always shown.
    auto *meta = new QHBoxLayout;
    meta->setSpacing(theme::GAP_S);
    auto *model = new QLabel(sysinfo::cpuModel().value_or(tr("Unknown CPU model")));
    model->setTextFormat(Qt::PlainText);
    model->setFont(smallFont(model, true));
    model->setProperty("smu", "small");
    meta->addWidget(model);
    version_ = new QLabel(tr("PM table version %1").arg(dash));
    version_->setTextFormat(Qt::PlainText);
    version_->setProperty("role", "muted");
    meta->addWidget(version_);
    liveIndicator_ = new QFrame;
    liveIndicator_->setObjectName(QStringLiteral("smuLiveIndicator"));
    liveIndicator_->setFixedSize(7, 7);
    theme::setLiveSheet(liveIndicator_, [] {
        return QStringLiteral("QFrame#smuLiveIndicator { background: %1; border-radius: 3px; }").arg(theme::OK);
    });
    meta->addStretch(1);
    meta->addWidget(liveIndicator_);
    status_ = new QLabel;
    status_->setTextFormat(Qt::PlainText);
    status_->setProperty("smu", "small");
    meta->addWidget(status_);
    timestamp_ = new QLabel;
    timestamp_->setProperty("role", "muted");
    meta->addWidget(timestamp_);
    retry_ = new QPushButton(tr("Retry"));
    retry_->setFixedHeight(theme::CONTROL_H - 4);
    retry_->hide();
    connect(retry_, &QPushButton::clicked, this, &SmuTelemetryTab::startStream);
    meta->addWidget(retry_);
    // Let the long labels give way (clip) instead of setting a wide minimum for the page.
    for (auto *label : {model, version_, status_, timestamp_}) label->setMinimumWidth(1);
    auto *groups = new QPushButton(tr("Sensor groups"));
    groups->setFixedHeight(theme::CONTROL_H - 4);
    groups->setToolTip(tr("Show or hide sensor groups"));
    groups->setMenu(new QMenu(groups));
    meta->addWidget(groups);
    root->addLayout(meta);

    // Row 2: the five headline readings.
    strip_ = new QFrame;
    strip_->setObjectName(QStringLiteral("smuStrip"));
    auto *summary = new QHBoxLayout(strip_);
    summary->setContentsMargins(theme::GAP_S, 3, theme::GAP_S, 3);
    summary->setSpacing(theme::GAP_S);
    const QStringList summaryNames{QStringLiteral("Tctl"), QStringLiteral("PPT Fast"),
                                   QStringLiteral("FCLK"), QStringLiteral("UCLK"), QStringLiteral("MCLK")};
    for (int column = 0; column < summaryNames.size(); ++column)
        summary_[column] = addChip(summary, summaryNames.at(column));
    root->addWidget(strip_);

    // Sensor groups flow into columns over the free width (see layoutCards).
    scroll_ = new QScrollArea;
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    board_ = new QFrame;
    columns_ = new QHBoxLayout(board_);
    columns_->setContentsMargins(0, 0, 0, 0);
    columns_->setSpacing(theme::GAP_S);
    scroll_->setWidget(board_);
    root->addWidget(scroll_, 1);

    auto *power = addCard(QStringLiteral("power"), tr("Power and Limits"));
    power_ = table(power, 7, {tr("Sensor"), tr("Reading"), tr("Limit")});
    power_->item(0, 0)->setText(QStringLiteral("PPT Fast"));
    candidateRow(power_, 1, QStringLiteral("PPT Slow"));
    candidateRow(power_, 2, QStringLiteral("STAPM"));
    power_->item(3, 0)->setText(QStringLiteral("TDC"));
    candidateRow(power_, 4, QStringLiteral("EDC"));
    power_->item(5, 0)->setText(tr("Tctl temperature"));
    candidateRow(power_, 6, tr("Socket power"));
    power_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);

    auto *clocks = addCard(QStringLiteral("clocks"), tr("Clocks and Voltages"));
    clocks_ = table(clocks, 8, {tr("Sensor"), tr("Reading")});
    const QStringList clockNames{QStringLiteral("FCLK"), QStringLiteral("UCLK"), QStringLiteral("MCLK"),
        QStringLiteral("VDDCR SoC"), QStringLiteral("VDD Misc"), QStringLiteral("cLDO VDDP"),
        QStringLiteral("VDDG IOD"), QStringLiteral("VDDG CCD")};
    for (int row = 0; row < clockNames.size(); ++row) clocks_->item(row, 0)->setText(clockNames.at(row));

    auto *rails = addCard(QStringLiteral("rails"), tr("Supply Rails"), true);
    rails_ = table(rails, 3, {tr("Rail"), QStringLiteral("VID (V)"), tr("Meas. (V)"),
                              QStringLiteral("I (A)"), QStringLiteral("P (W)"), tr("VRM (°C)")},
                   {{}, tr("Requested VID (V)"), tr("Measured voltage (V)"), tr("Current (A)"), tr("Power (W)")});
    rails_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    rails_->item(0, 0)->setText(QStringLiteral("CPU"));
    rails_->item(1, 0)->setText(QStringLiteral("SoC"));
    rails_->item(2, 0)->setText(QStringLiteral("Misc"));

    auto *l3 = addCard(QStringLiteral("l3"), tr("L3 temperatures"), true);
    l3_ = table(l3, 2, {tr("Sensor"), tr("Reading")});
    l3_->item(0, 0)->setText(QStringLiteral("CCD0 L3"));
    l3_->item(1, 0)->setText(QStringLiteral("CCD1 L3"));

    auto *cores = addCard(QStringLiteral("cores"), tr("Cores"), true);
    cores_ = table(cores, 16, {tr("Slot"), QStringLiteral("°C"), QStringLiteral("V"),
                               QStringLiteral("C0 %"), QStringLiteral("CC1 %"), QStringLiteral("CC6 %")},
                   {tr("SMU slot"), tr("Temperature (°C)"), tr("Voltage (V)")});
    for (int slot = 0; slot < cores_->rowCount(); ++slot) cores_->item(slot, 0)->setText(QString::number(slot));

    buildGroupMenu(groups->menu());
    for (const auto &card : cards_) {
        card.frame->setVisible(shown(card.id));
        card.body->setVisible(!folded_.contains(card.id));
        card.fold->setText(folded_.contains(card.id) ? QStringLiteral("▸") : QStringLiteral("▾"));
    }
    strip_->setVisible(shown(QStringLiteral("summary")));
    layoutCards(true);

    freshness_ = new QTimer(this);
    freshness_->setSingleShot(true);
    freshness_->setInterval(3500);
    connect(freshness_, &QTimer::timeout, this, [this] { showStatus(tr("No new SMU sample received.")); });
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
    layoutCards();
}

QVBoxLayout *SmuTelemetryTab::addCard(const QString &id, const QString &title, bool candidate) {
    auto *frame = new QFrame(board_);
    frame->setObjectName(QStringLiteral("smuCard"));
    frame->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto *outer = new QVBoxLayout(frame);
    outer->setContentsMargins(theme::GAP_XS + 2, 3, theme::GAP_XS + 2, theme::GAP_XS + 2);
    outer->setSpacing(3);

    auto *head = new QHBoxLayout;
    head->setSpacing(theme::GAP_XS);
    auto *name = new QLabel(title);
    name->setObjectName(QStringLiteral("smuCardTitle"));
    name->setFont(smallFont(name, true));
    head->addWidget(name);
    if (candidate) {
        auto *tag = new QLabel(tr("candidate"));
        tag->setProperty("role", "muted");
        tag->setToolTip(tr("Candidate mapping"));
        head->addWidget(tag);
    }
    head->addStretch(1);
    const auto button = [&](const QString &text, const QString &tip) {
        auto *b = new QToolButton;
        b->setObjectName(QStringLiteral("smuCardButton"));
        b->setText(text);
        b->setToolTip(tip);
        b->setAutoRaise(true);
        b->setCursor(Qt::PointingHandCursor);
        head->addWidget(b);
        return b;
    };
    auto *fold = button(QStringLiteral("▾"), tr("Collapse or expand"));
    auto *close = button(QStringLiteral("×"), tr("Hide this group"));
    outer->addLayout(head);

    auto *body = new QWidget;
    auto *content = new QVBoxLayout(body);
    content->setContentsMargins(0, 0, 0, 0);
    content->setSpacing(theme::GAP_XS);
    outer->addWidget(body);

    connect(fold, &QToolButton::clicked, this, [this, id] { setFolded(id, !folded_.contains(id)); });
    connect(close, &QToolButton::clicked, this, [this, id] { setShown(id, false); });
    cards_.push_back({id, title, frame, body, fold});
    return content;
}

// One checkbox per group. A widget action keeps the menu open while several groups are toggled.
void SmuTelemetryTab::buildGroupMenu(QMenu *menu) {
    const auto add = [this, menu](const QString &id, const QString &title) {
        auto *box = new QCheckBox(title);
        box->setStyleSheet(QStringLiteral("QCheckBox { padding: 3px 12px; }"));
        box->setChecked(shown(id));
        connect(box, &QCheckBox::toggled, this, [this, id](bool on) { setShown(id, on); });
        auto *action = new QWidgetAction(menu);
        action->setDefaultWidget(box);
        menu->addAction(action);
        toggles_[id] = box;
    };
    add(QStringLiteral("summary"), tr("Overview"));
    for (const auto &card : cards_) add(card.id, card.title);
    menu->addSeparator();
    menu->addAction(tr("Reset to default"), this, [this] {
        setShown(QStringLiteral("summary"), true);
        for (const auto &card : cards_) {
            setShown(card.id, true);
            setFolded(card.id, false);
        }
    });
}

void SmuTelemetryTab::setShown(const QString &id, bool visible) {
    if (visible == shown(id)) return;
    if (visible) hidden_.remove(id); else hidden_.insert(id);
    if (const auto it = toggles_.find(id); it != toggles_.end()) {
        const QSignalBlocker block(it->second);
        it->second->setChecked(visible);
    }
    saveGroups();
    if (id == QLatin1String("summary")) strip_->setVisible(visible);
    for (const auto &card : cards_) if (card.id == id) card.frame->setVisible(visible);
    layoutCards(true);
    // A group that was hidden missed the samples that arrived meanwhile.
    if (visible && !lastSample_.isEmpty()) fill(lastSample_);
}

void SmuTelemetryTab::setFolded(const QString &id, bool folded) {
    if (folded) folded_.insert(id); else folded_.remove(id);
    for (const auto &card : cards_) {
        if (card.id != id) continue;
        card.body->setVisible(!folded);
        card.fold->setText(folded ? QStringLiteral("▸") : QStringLiteral("▾"));
    }
    saveGroups();
    layoutCards(true);
}

void SmuTelemetryTab::saveGroups() const {
    QSettings out(iniPath(), QSettings::IniFormat);
    const auto write = [&out](const QString &key, const QSet<QString> &ids) {
        if (ids.isEmpty()) out.remove(key); else out.setValue(key, QStringList(ids.begin(), ids.end()));
    };
    write(QStringLiteral("smu_telemetry/hidden"), hidden_);
    write(QStringLiteral("smu_telemetry/folded"), folded_);
}

// Cards are dealt, in order, to whichever column is currently shortest.
void SmuTelemetryTab::layoutCards(bool force) {
    const int gap = columns_->spacing();
    const int available = width() - contentsMargins().left() - contentsMargins().right()
                        - 2 * theme::GAP_S - style()->pixelMetric(QStyle::PM_ScrollBarExtent);
    const int visible = int(std::count_if(cards_.begin(), cards_.end(),
                                          [this](const Card &c) { return shown(c.id); }));
    const int count = std::clamp((available + gap) / (kMinCardWidth + gap), 1, std::max(1, std::min(visible, kMaxColumns)));
    if (!force && count == columnCount_) return;
    columnCount_ = count;

    while (auto *item = columns_->takeAt(0)) {
        if (auto *column = item->layout()) while (auto *child = column->takeAt(0)) delete child;
        delete item;
    }
    std::vector<QVBoxLayout *> columns;
    std::vector<int> heights(size_t(count), 0);
    for (int i = 0; i < count; ++i) {
        auto *column = new QVBoxLayout;
        column->setSpacing(gap);
        columns_->addLayout(column, 1);
        columns.push_back(column);
    }
    for (const auto &card : cards_) {
        if (!shown(card.id)) continue;
        const auto shortest = std::min_element(heights.begin(), heights.end()) - heights.begin();
        columns[size_t(shortest)]->addWidget(card.frame);
        heights[size_t(shortest)] += card.frame->sizeHint().height() + gap;
    }
    for (auto *column : columns) column->addStretch(1);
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
    liveIndicator_->setVisible(message.isEmpty());
    status_->setText(message.isEmpty() ? tr("Live") : message);
    if (!sampleMs_) {
        timestamp_->setText(tr("No sample yet"));
        return;
    }
    const auto sampleTime = QDateTime::fromMSecsSinceEpoch(sampleMs_);
    const QString time = QLocale().toString(sampleTime.date(), QLocale::ShortFormat)
                       + QLatin1Char(' ') + sampleTime.time().toString(QStringLiteral("HH:mm:ss"));
    timestamp_->setText(message.isEmpty()
        ? tr("Sample at %1").arg(time) : tr("Stale sample from %1 (PM table %2)").arg(time, sampleVersion_));
}


void SmuTelemetryTab::showSample(const QJsonObject &sample) {
    const QString version = sample.value("version").toString(dash);
    version_->setText(tr("PM table version %1").arg(version));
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
    const auto stamp = sample.value("sample_ms").toInteger();
    if (sample.value("cores").toArray().size() != cores_->rowCount() || stamp <= 0) {
        showStatus(tr("Invalid SMU telemetry response."));
        return;
    }

    lastSample_ = sample;
    fill(sample);
    sampleMs_ = stamp;
    sampleVersion_ = version;
    showStatus();
    freshness_->start();
}

// Only groups that are on screen are updated.
void SmuTelemetryTab::fill(const QJsonObject &sample) {
    const auto set = [](QTableWidget *view, int row, int column, const QString &text) {
        view->item(row, column)->setText(text);
    };
    const auto limits = sample.value("limits").toObject();
    const auto clocks = sample.value("clocks").toObject();
    const QString watts = QStringLiteral("W"), amps = QStringLiteral("A"), celsius = QStringLiteral("°C");

    if (shown(QStringLiteral("summary"))) {
        const auto fast = limits.value("ppt_fast").toObject();
        summary_[0]->setText(display(limits.value("tctl").toObject().value("value"), 2, celsius));
        summary_[1]->setText(fast.value("value").isDouble() && fast.value("limit").isDouble()
            ? tr("%1 / %2 W").arg(display(fast.value("value"), 2), display(fast.value("limit"), 2))
            : display(fast.value("value"), 2, watts));
        const char *const clockKeys[] = {"fclk", "uclk", "mclk"};
        for (int i = 0; i < 3; ++i)
            summary_[i + 2]->setText(display(clocks.value(QLatin1String(clockKeys[i])), 0, QStringLiteral("MHz")));
    }

    if (shown(QStringLiteral("power"))) {
        const char *const limitKeys[] = {"ppt_fast", "ppt_slow", "stapm", "tdc", "edc", "tctl"};
        const QString units[] = {watts, watts, watts, amps, amps, celsius};
        for (int row = 0; row < std::ssize(limitKeys); ++row) {
            const auto limit = limits.value(QLatin1String(limitKeys[row])).toObject();
            set(power_, row, 1, display(limit.value("value"), 2, units[row]));
            set(power_, row, 2, display(limit.value("limit"), 2, units[row]));
        }
        set(power_, std::ssize(limitKeys), 1, display(sample.value("socket_power"), 2, watts));
    }

    if (shown(QStringLiteral("clocks"))) {
        const char *const clockKeys[] = {"fclk", "uclk", "mclk"};
        for (int row = 0; row < 3; ++row)
            set(clocks_, row, 1, display(clocks.value(QLatin1String(clockKeys[row])), 0, QStringLiteral("MHz")));
        const auto volts = sample.value("voltages").toObject();
        const char *const voltageKeys[] = {"vddcr_soc", "vdd_misc", "vddp", "vddg_iod", "vddg_ccd"};
        for (int i = 0; i < 5; ++i)
            set(clocks_, i + 3, 1, display(volts.value(QLatin1String(voltageKeys[i])), 3, QStringLiteral("V")));
    }

    if (shown(QStringLiteral("rails"))) {
        const auto rails = sample.value("rails").toObject();
        const char *const railKeys[] = {"cpu", "soc", "misc"};
        const char *const railFields[] = {"vid", "voltage", "current", "power", "temperature"};
        for (int row = 0; row < rails_->rowCount(); ++row) {
            const auto rail = rails.value(QLatin1String(railKeys[row])).toObject();
            for (int i = 0; i < 5; ++i)
                set(rails_, row, i + 1, display(rail.value(QLatin1String(railFields[i])), i < 2 ? 3 : 2));
        }
    }

    if (shown(QStringLiteral("l3"))) {
        set(l3_, 0, 1, display(sample.value("ccd0_l3"), 2, celsius));
        set(l3_, 1, 1, display(sample.value("ccd1_l3"), 2, celsius));
    }

    if (shown(QStringLiteral("cores"))) {
        const auto cores = sample.value("cores").toArray();
        const char *const coreFields[] = {"temperature", "voltage", "c0", "cc1", "cc6"};
        for (int slot = 0; slot < cores.size(); ++slot) {
            const auto core = cores.at(slot).toObject();
            for (int i = 0; i < 5; ++i)
                set(cores_, slot, i + 1, display(core.value(QLatin1String(coreFields[i])), i == 1 ? 3 : 2));
        }
    }
}
