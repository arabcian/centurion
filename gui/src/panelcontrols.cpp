#include "panelcontrols.h"
#include "consolelog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QProcess>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>

#include <functional>

namespace {
using Result = std::function<void(const QJsonObject &)>;

void runSessionControl(QObject *owner, const QStringList &args, const Result &done) {
    QString tool = QStandardPaths::findExecutable(QStringLiteral("centurion-display"));
    if (tool.isEmpty()) tool = QStringLiteral("/usr/bin/centurion-display");
    auto *process = new QProcess(owner);
    consolelog::watch(process);
    QObject::connect(process, &QProcess::finished, owner, [process, done](int, QProcess::ExitStatus) {
        const auto reply = QJsonDocument::fromJson(process->readAllStandardOutput().trimmed()).object();
        done(reply);
        process->deleteLater();
    });
    QObject::connect(process, &QProcess::errorOccurred, owner, [process, done](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        done(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), process->errorString()}});
        process->deleteLater();
    });
    QTimer::singleShot(20000, process, [process] {
        if (process->state() != QProcess::NotRunning) process->kill();
    });
    process->start(tool, args);
}
}

PanelControlsDialog::PanelControlsDialog(QWidget *parent) : QDialog(parent) {
    setWindowTitle(tr("Panel Controls"));
    auto *layout = new QVBoxLayout(this);
    auto *intro = new QLabel(tr("Settings apply to the built-in screen. Available modes, scaling and color controls depend on your display and desktop session."));
    intro->setWordWrap(true);
    intro->setProperty("role", "muted");
    layout->addWidget(intro);

    auto *brightness = new QFormLayout;
    bright_ = new QSlider(Qt::Horizontal);
    bright_->setRange(1, 100);
    brightValue_ = new QLabel(QStringLiteral("—"));
    setBright_ = new QPushButton(tr("Apply"));
    setBright_->setEnabled(false);
    auto *brightRow = new QHBoxLayout;
    brightRow->addWidget(bright_, 1);
    brightRow->addWidget(brightValue_);
    brightRow->addWidget(setBright_);
    brightness->addRow(tr("Brightness"), brightRow);
    layout->addLayout(brightness);

    modeControls_ = new QWidget;
    auto *form = new QFormLayout(modeControls_);
    form->setContentsMargins(0, 0, 0, 0);
    auto addSetting = [form](const QString &label, QWidget *input, QPushButton *&button) {
        auto *row = new QHBoxLayout;
        row->addWidget(input, 1);
        button = new QPushButton(tr("Apply"));
        button->setEnabled(false);
        row->addWidget(button);
        form->addRow(label, row);
    };
    rates_ = new QComboBox;
    modes_ = new QComboBox;
    scale_ = new QDoubleSpinBox;
    scale_->setRange(50.0, 400.0);
    scale_->setSuffix(QStringLiteral(" %"));
    scale_->setSingleStep(5.0);
    hdr_ = new QComboBox;
    wcg_ = new QComboBox;
    for (auto *choice : {hdr_, wcg_}) {
        choice->addItem(tr("Off"), QStringLiteral("off"));
        choice->addItem(tr("On"), QStringLiteral("on"));
    }
    addSetting(tr("Refresh rate"), rates_, setRate_);
    addSetting(tr("Resolution and refresh rate"), modes_, setMode_);
    addSetting(tr("Display scale"), scale_, setScale_);
    addSetting(tr("HDR"), hdr_, setHdr_);
    addSetting(tr("Wide color gamut"), wcg_, setWcg_);
    colorProfile_ = new QComboBox;
    colorProfile_->setPlaceholderText(tr("Choose a color profile"));
    colorProfile_->addItem(tr("Panel profile (EDID)"), QStringLiteral("edid"));
    colorProfile_->addItem(tr("Standard sRGB"), QStringLiteral("srgb"));
    addSetting(tr("Color profile"), colorProfile_, setColorProfile_);
    layout->addWidget(modeControls_);

    status_ = new QLabel;
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setProperty("role", "muted");
    layout->addWidget(status_);
    auto *close = new QPushButton(tr("Close"));
    layout->addWidget(close, 0, Qt::AlignRight);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);

    connect(bright_, &QSlider::valueChanged, this, [this](int percent) {
        brightValue_->setText(QStringLiteral("%1 %").arg(percent));
    });
    connect(setBright_, &QPushButton::clicked, this, [this] {
        setBright_->setEnabled(false);
        runSessionControl(this, {QStringLiteral("set-brightness"), QString::number(bright_->value())}, [this](const QJsonObject &reply) {
            setBright_->setEnabled(true);
            status_->setText(reply.value("ok").toBool() ? reply.value("message").toString()
                                                         : reply.value("error").toString(tr("Brightness command failed.")));
        });
    });
    connect(setRate_, &QPushButton::clicked, this, [this] {
        apply({QStringLiteral("set-refresh"), QString::number(rates_->currentData().toDouble(), 'g', 15)});
    });
    connect(setMode_, &QPushButton::clicked, this, [this] {
        const auto mode = modes_->currentData().toStringList();
        if (mode.size() == 3) apply(QStringList{QStringLiteral("set-mode")} + mode);
    });
    connect(setScale_, &QPushButton::clicked, this, [this] {
        apply({QStringLiteral("set-scale"), QString::number(scale_->value() / 100, 'g', 15)});
    });
    connect(setHdr_, &QPushButton::clicked, this, [this] {
        apply({QStringLiteral("set-hdr"), hdr_->currentData().toString()});
    });
    connect(setWcg_, &QPushButton::clicked, this, [this] {
        apply({QStringLiteral("set-wcg"), wcg_->currentData().toString()});
    });

    connect(colorProfile_, &QComboBox::currentIndexChanged, this, [this](int index) {
        setColorProfile_->setEnabled(colorProfile_->isEnabled() && index >= 0);
    });
    connect(setColorProfile_, &QPushButton::clicked, this, [this] {
        apply({QStringLiteral("set-color-profile"), colorProfile_->currentData().toString()});
    });

    runSessionControl(this, {QStringLiteral("brightness")}, [this](const QJsonObject &reply) {
        if (!reply.value("ok").toBool()) {
            brightValue_->setText(tr("Unavailable"));
            bright_->setEnabled(false);
            return;
        }
        const int percent = qBound(1, reply.value("percent").toInt(), 100);
        bright_->setValue(percent);
        brightValue_->setText(QStringLiteral("%1 %").arg(percent));
        setBright_->setEnabled(true);
    });
    runSessionControl(this, {QStringLiteral("list")}, [this](const QJsonObject &reply) {
        updatePanel(reply);
        if (!reply.value("ok").toBool())
            status_->setText(reply.value("error").toString(tr("Display controls are unavailable in this session.")));
    });
}

void PanelControlsDialog::updatePanel(const QJsonObject &state) {
    rates_->clear();
    const double current = state.value("current").toDouble(-1);
    for (const QJsonValue &rate : state.value("rates").toArray()) {
        const double hz = rate.toDouble();
        rates_->addItem(tr("%1 Hz").arg(hz, 0, 'f', 2), hz);
        if (qAbs(hz - current) < 0.03) rates_->setCurrentIndex(rates_->count() - 1);
    }
    modes_->clear();
    for (const auto &entry : state.value("modes").toArray()) {
        const QJsonObject m = entry.toObject();
        const int width = m.value("width").toInt(), height = m.value("height").toInt();
        const double hz = m.value("refresh").toDouble();
        modes_->addItem(tr("%1 × %2 at %3 Hz").arg(width).arg(height).arg(hz, 0, 'f', 2),
                        QStringList{QString::number(width), QString::number(height), QString::number(hz, 'g', 15)});
        if (m.value("current").toBool()) modes_->setCurrentIndex(modes_->count() - 1);
    }
    const auto scale = state.value("scale"), hdr = state.value("hdr"), wcg = state.value("wcg");
    const bool scaleAvailable = scale.isDouble();
    if (scaleAvailable) scale_->setValue(scale.toDouble() * 100);
    hdr_->setCurrentIndex(hdr.isBool() ? int(hdr.toBool()) : -1);
    wcg_->setCurrentIndex(wcg.isBool() ? int(wcg.toBool()) : -1);
    rates_->setEnabled(rates_->count() > 0);
    modes_->setEnabled(modes_->count() > 0);
    scale_->setEnabled(scaleAvailable);
    hdr_->setEnabled(hdr.isBool());
    wcg_->setEnabled(wcg.isBool());
    setRate_->setEnabled(rates_->isEnabled());
    setMode_->setEnabled(modes_->isEnabled());
    setScale_->setEnabled(scale_->isEnabled());
    setHdr_->setEnabled(hdr_->isEnabled());
    setWcg_->setEnabled(wcg_->isEnabled());
    colorProfile_->setEnabled(state.value("color_profile").toBool());
    colorProfile_->setCurrentIndex(-1);
    setColorProfile_->setEnabled(false);
}

void PanelControlsDialog::apply(const QStringList &args) {
    modeControls_->setEnabled(false);
    status_->setText(tr("Applying display setting…"));
    runSessionControl(this, args, [this](const QJsonObject &reply) {
        const QString result = reply.value("ok").toBool() ? reply.value("message").toString()
                                                           : reply.value("error").toString(tr("Display command failed."));
        runSessionControl(this, {QStringLiteral("list")}, [this, result](const QJsonObject &state) {
            modeControls_->setEnabled(true);
            updatePanel(state);
            status_->setText(state.value("ok").toBool() ? result : result + QLatin1Char('\n')
                + state.value("error").toString(tr("Could not read back the panel settings.")));
        });
    });
}

AudioControlsDialog::AudioControlsDialog(QWidget *parent) : QDialog(parent) {
    setWindowTitle(tr("Audio Controls"));
    auto *layout = new QVBoxLayout(this);
    auto *form = new QFormLayout;
    auto addEndpoint = [this, form](const QString &label, const QString &endpoint) {
        auto *row = new QWidget;
        auto *volume = new QSpinBox;
        volume->setRange(0, 100);
        volume->setSuffix(QStringLiteral(" %"));
        auto *apply = new QPushButton(tr("Set volume"));
        auto *mute = new QCheckBox(tr("Muted"));
        auto *status = new QLabel;
        status->setWordWrap(true);
        status->setTextFormat(Qt::PlainText);
        status->setProperty("role", "muted");
        auto *controls = new QHBoxLayout(row);
        controls->setContentsMargins(0, 0, 0, 0);
        controls->addWidget(volume);
        controls->addWidget(apply);
        controls->addWidget(mute);
        form->addRow(label, row);
        form->addRow(QString(), status);
        const Controls ui{row, volume, mute, status};
        connect(apply, &QPushButton::clicked, this, [this, endpoint, ui] {
            change(endpoint, ui, {QStringLiteral("volume"), QString::number(ui.volume->value())});
        });
        connect(mute, &QCheckBox::clicked, this, [this, endpoint, ui](bool muted) {
            change(endpoint, ui, {QStringLiteral("mute"), muted ? QStringLiteral("on") : QStringLiteral("off")});
        });
        change(endpoint, ui);
        return ui;
    };
    const auto speaker = addEndpoint(tr("Default output"), QStringLiteral("speaker"));
    const auto mic = addEndpoint(tr("Default microphone"), QStringLiteral("microphone"));
    layout->addLayout(form);
    auto *buttons = new QHBoxLayout;
    auto *refresh = new QPushButton(tr("Refresh"));
    auto *close = new QPushButton(tr("Close"));
    buttons->addStretch(1);
    buttons->addWidget(refresh);
    buttons->addWidget(close);
    layout->addLayout(buttons);
    connect(refresh, &QPushButton::clicked, this, [this, speaker, mic] {
        change(QStringLiteral("speaker"), speaker);
        change(QStringLiteral("microphone"), mic);
    });
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
}

void AudioControlsDialog::change(const QString &endpoint, const Controls &ui, const QStringList &args) {
    if (ui.row->property("busy").toBool()) return;
    ui.row->setProperty("busy", true);
    ui.row->setEnabled(false);
    const QStringList query{QStringLiteral("audio"), endpoint};
    auto render = [this, ui](const QJsonObject &state, const QString &error) {
        const bool ok = state.value("ok").toBool();
        if (ok) {
            const int volume = state.value("volume").toInt();
            ui.volume->setValue(qBound(0, volume, 100));
            const QSignalBlocker blocker(ui.muted);
            ui.muted->setChecked(state.value("muted").toBool());
            ui.status->setText(error.isEmpty() && volume > 100 ? tr("Current volume: %1 %").arg(volume) : error);
        } else {
            const QString detail = state.value("error").toString(tr("Audio control is unavailable."));
            ui.status->setText(error.isEmpty() ? detail : error + QLatin1Char('\n') + detail);
        }
        ui.row->setEnabled(ok);
        ui.row->setProperty("busy", false);
    };
    runSessionControl(this, query + args, [this, query, args, render](const QJsonObject &state) {
        if (args.isEmpty() || state.value("ok").toBool()) {
            render(state, {});
            return;
        }
        const QString error = state.value("error").toString(tr("Audio command failed."));
        runSessionControl(this, query, [render, error](const QJsonObject &actual) { render(actual, error); });
    });
}
