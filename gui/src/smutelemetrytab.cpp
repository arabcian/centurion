#include "smutelemetrytab.h"

#include "consolelog.h"
#include "privileged.h"
#include "simulationguard.h"
#include "sysinfo.h"
#include "telemetryreadout.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QGroupBox>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QProcess>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <iterator>

namespace {
const QString dash = QStringLiteral("—");

QTableWidget *table(QVBoxLayout *layout, int rows, const QStringList &columns) {
    auto *view = new QTableWidget(rows, columns.size());
    view->setHorizontalHeaderLabels(columns);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setAlternatingRowColors(true);
    view->setShowGrid(false);
    view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->verticalHeader()->hide();
    auto *header = view->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Stretch);
    header->setMinimumSectionSize(48);
    view->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    for (int column = 0; column < columns.size(); ++column) {
        const auto alignment = column == 0 ? Qt::AlignLeft : Qt::AlignRight;
        view->horizontalHeaderItem(column)->setTextAlignment(alignment | Qt::AlignVCenter);
    }
    const auto fitHeight = [view, header] {
        view->setFixedHeight(header->sizeHint().height() + view->verticalHeader()->length()
                             + 2 * view->frameWidth());
    };
    QObject::connect(header, &QHeaderView::geometriesChanged, view, fitHeight);
    QObject::connect(view->verticalHeader(), &QHeaderView::sectionResized, view, fitHeight);
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns.size(); ++column) {
            auto *item = new QTableWidgetItem(dash);
            if (column) item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            view->setItem(row, column, item);
        }
    }
    layout->addWidget(view);
    fitHeight();
    return view;
}

QVBoxLayout *section(QBoxLayout *parent, const QString &title, int stretch = 0) {
    auto *group = new QGroupBox(title);
    group->setObjectName(QStringLiteral("box_grey"));
    parent->addWidget(group, stretch);
    auto *layout = new QVBoxLayout(group);
    layout->setContentsMargins(theme::GAP_XS, 0, theme::GAP_XS, theme::GAP_XS);
    layout->setSpacing(theme::GAP_XS);
    return layout;
}

QString display(const QJsonValue &value, int decimals, const QString &unit = {}) {
    if (!value.isDouble()) return dash;
    const QString number = QLocale().toString(value.toDouble(), 'f', decimals);
    return unit.isEmpty() ? number : number + QLatin1Char(' ') + unit;
}
} // namespace

SmuTelemetryTab::SmuTelemetryTab(QWidget *parent) : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(theme::GAP_S);
    auto *overview = section(root, tr("Overview"));
    auto *meta = new QHBoxLayout;
    auto *model = new QLabel(sysinfo::cpuModel().value_or(tr("Unknown CPU model")));
    model->setTextFormat(Qt::PlainText);
    model->setWordWrap(true);
    model->setProperty("role", "value");
    meta->addWidget(model, 1);
    version_ = new QLabel(tr("PM table version %1").arg(dash));
    version_->setTextFormat(Qt::PlainText);
    version_->setProperty("role", "muted");
    version_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    meta->addWidget(version_);
    overview->addLayout(meta);

    auto *summary = new QHBoxLayout;
    summary->setSpacing(theme::GAP_S);
    const QStringList summaryNames{QStringLiteral("Tctl"), QStringLiteral("PPT Fast"),
                                   QStringLiteral("FCLK"), QStringLiteral("UCLK"), QStringLiteral("MCLK")};
    for (int column = 0; column < summaryNames.size(); ++column)
        summary_[column] = telemetryui::addReading(summary, summaryNames.at(column));
    overview->addLayout(summary);

    auto *statusRow = new QHBoxLayout;
    liveIndicator_ = new QFrame;
    liveIndicator_->setObjectName(QStringLiteral("smuLiveIndicator"));
    liveIndicator_->setFixedSize(8, 8);
    theme::setLiveSheet(liveIndicator_, [] {
        return QStringLiteral("QFrame#smuLiveIndicator { background: %1; border-radius: 4px; }").arg(theme::OK);
    });
    statusRow->addWidget(liveIndicator_);
    status_ = new QLabel;
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    statusRow->addWidget(status_, 1);
    timestamp_ = new QLabel;
    timestamp_->setProperty("role", "muted");
    timestamp_->setWordWrap(true);
    timestamp_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    statusRow->addWidget(timestamp_, 1);
    retry_ = new QPushButton(tr("Retry"));
    retry_->hide();
    connect(retry_, &QPushButton::clicked, this, &SmuTelemetryTab::startStream);
    statusRow->addWidget(retry_);
    overview->addLayout(statusRow);

    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *content = new QWidget;
    auto *body = new QVBoxLayout(content);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(theme::GAP_S);
    scroll->setWidget(content);
    root->addWidget(scroll, 1);

    const auto candidate = [this](const QString &name) {
        return tr("%1 · %2").arg(name, tr("Candidate mapping"));
    };
    powerAndClocks_ = new QBoxLayout(QBoxLayout::TopToBottom);
    powerAndClocks_->setSpacing(theme::GAP_S);
    body->addLayout(powerAndClocks_);
    auto *power = section(powerAndClocks_, tr("Power and Limits"), 1);
    power_ = table(power, 7, {tr("Sensor"), tr("Reading"), tr("Limit")});
    const QStringList powerNames{QStringLiteral("PPT Fast"), candidate(QStringLiteral("PPT Slow")),
                                 candidate(QStringLiteral("STAPM")), QStringLiteral("TDC"),
                                 tr("EDC (candidate reading)"), tr("Tctl temperature"), candidate(tr("Socket power"))};
    for (int row = 0; row < powerNames.size(); ++row) power_->item(row, 0)->setText(powerNames.at(row));
    power_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    power->addStretch();

    auto *clocks = section(powerAndClocks_, tr("Clocks and Voltages"), 1);
    clocks_ = table(clocks, 8, {tr("Sensor"), tr("Reading")});
    const QStringList clockNames{QStringLiteral("FCLK"), QStringLiteral("UCLK"), QStringLiteral("MCLK"),
        QStringLiteral("VDDCR SoC"), QStringLiteral("VDD Misc"), QStringLiteral("cLDO VDDP"),
        QStringLiteral("VDDG IOD"), QStringLiteral("VDDG CCD")};
    for (int row = 0; row < clockNames.size(); ++row) clocks_->item(row, 0)->setText(clockNames.at(row));
    clocks->addStretch();

    rails_ = table(section(body, candidate(tr("Supply Rails"))), 3,
                   {tr("Rail"), tr("Requested VID (V)"), tr("Measured voltage (V)"),
                    tr("Current (A)"), tr("Power (W)"), tr("VRM (°C)")});
    rails_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    rails_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    rails_->item(0, 0)->setText(QStringLiteral("CPU"));
    rails_->item(1, 0)->setText(QStringLiteral("SoC"));
    rails_->item(2, 0)->setText(QStringLiteral("Misc"));

    auto *cores = section(body, candidate(tr("Cores")));
    l3_ = table(cores, 2, {tr("Sensor"), tr("Reading")});
    l3_->item(0, 0)->setText(tr("CCD0 L3 temperature"));
    l3_->item(1, 0)->setText(tr("CCD1 L3 temperature"));
    cores_ = table(cores, 16, {tr("SMU slot"), tr("Temperature (°C)"), tr("Voltage (V)"),
                              QStringLiteral("C0 (%)"), QStringLiteral("CC1 (%)"), QStringLiteral("CC6 (%)")});
    cores_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    for (int slot = 0; slot < cores_->rowCount(); ++slot) {
        cores_->item(slot, 0)->setText(QString::number(slot));
    }
    body->addStretch();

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
    // Leave room for the long mapping labels and both numeric columns.
    const int pairedWidth = 2 * (power_->horizontalHeader()->sectionSize(0)
        + 2 * fontMetrics().horizontalAdvance(QStringLiteral("999.99 °C")) + 64);
    powerAndClocks_->setDirection(width() >= pairedWidth ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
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
    const auto cores = sample.value("cores").toArray();
    const auto stamp = sample.value("sample_ms").toInteger();
    if (cores.size() != cores_->rowCount() || stamp <= 0) {
        showStatus(tr("Invalid SMU telemetry response."));
        return;
    }

    const auto limits = sample.value("limits").toObject();
    const char *const limitKeys[] = {"ppt_fast", "ppt_slow", "stapm", "tdc", "edc", "tctl"};
    const QString units[] = {QStringLiteral("W"), QStringLiteral("W"), QStringLiteral("W"),
                             QStringLiteral("A"), QStringLiteral("A"), QStringLiteral("°C")};
    for (int row = 0; row < std::ssize(limitKeys); ++row) {
        const auto limit = limits.value(QLatin1String(limitKeys[row])).toObject();
        power_->item(row, 1)->setText(display(limit.value("value"), 2, units[row]));
        power_->item(row, 2)->setText(display(limit.value("limit"), 2, units[row]));
    }
    power_->item(std::size(limitKeys), 1)->setText(display(sample.value("socket_power"), 2, units[0]));
    summary_[0]->setText(power_->item(5, 1)->text());
    const auto fast = limits.value("ppt_fast").toObject();
    const auto fastReading = fast.value("value");
    const auto fastLimit = fast.value("limit");
    summary_[1]->setText(fastReading.isDouble() && fastLimit.isDouble()
        ? tr("%1 / %2 W").arg(display(fastReading, 2), display(fastLimit, 2))
        : power_->item(0, 1)->text());

    const auto clocks = sample.value("clocks").toObject();
    const char *const clockKeys[] = {"fclk", "uclk", "mclk"};
    for (int row = 0; row < 3; ++row) {
        const auto reading = display(clocks.value(QLatin1String(clockKeys[row])), 0, QStringLiteral("MHz"));
        clocks_->item(row, 1)->setText(reading);
        summary_[row + 2]->setText(reading);
    }
    const auto volts = sample.value("voltages").toObject();
    const char *const voltageKeys[] = {"vddcr_soc", "vdd_misc", "vddp", "vddg_iod", "vddg_ccd"};
    for (int i = 0; i < 5; ++i) {
        clocks_->item(i + 3, 1)->setText(display(volts.value(QLatin1String(voltageKeys[i])), 3, QStringLiteral("V")));
    }

    const auto rails = sample.value("rails").toObject();
    const char *const railKeys[] = {"cpu", "soc", "misc"};
    const char *const railFields[] = {"vid", "voltage", "current", "power", "temperature"};
    for (int row = 0; row < rails_->rowCount(); ++row) {
        const auto rail = rails.value(QLatin1String(railKeys[row])).toObject();
        for (int i = 0; i < 5; ++i) {
            rails_->item(row, i + 1)->setText(display(rail.value(QLatin1String(railFields[i])), i < 2 ? 3 : 2));
        }
    }
    const char *const coreFields[] = {"temperature", "voltage", "c0", "cc1", "cc6"};
    for (int slot = 0; slot < cores.size(); ++slot) {
        const auto core = cores.at(slot).toObject();
        for (int i = 0; i < 5; ++i) {
            cores_->item(slot, i + 1)->setText(display(core.value(QLatin1String(coreFields[i])), i == 1 ? 3 : 2));
        }
    }
    l3_->item(0, 1)->setText(display(sample.value("ccd0_l3"), 2, QStringLiteral("°C")));
    l3_->item(1, 1)->setText(display(sample.value("ccd1_l3"), 2, QStringLiteral("°C")));

    sampleMs_ = stamp;
    sampleVersion_ = version;
    showStatus();
    freshness_->start();
}
