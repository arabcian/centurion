#include "syncdialog.h"
#include "consolelog.h"
#include "theme.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <QtEndian>
#include <cmath>
#include <numbers>

SyncDialog::SyncDialog(QWidget *parent) : QDialog(parent), sound_(clicks()) {
    setWindowTitle(tr("Sync Light and Sound"));
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(theme::GAP_M);
    auto *intro = new QLabel(tr("You hear a steady click, and the keyboard flashes with it. Move the slider until you hear and see both at "
                                "the same moment. Pause other sound first."));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    output_ = new QLabel;
    output_->setObjectName(QStringLiteral("syncOutput"));
    output_->setTextFormat(Qt::PlainText);
    output_->setWordWrap(true);
    layout->addWidget(output_);

    slider_ = new QSlider(Qt::Horizontal);
    slider_->setObjectName(QStringLiteral("syncSlider"));
    slider_->setRange(Earliest, Latest);
    slider_->setSingleStep(5);
    slider_->setPageStep(20);
    slider_->setMinimumWidth(420);
    slider_->setAccessibleName(tr("Light against sound"));
    layout->addWidget(slider_);
    auto *ends = new QHBoxLayout;
    auto *early = new QLabel(tr("Light earlier")), *late = new QLabel(tr("Light later"));
    for (auto *l : {early, late}) l->setProperty("role", "muted");
    value_ = new QLabel;
    value_->setObjectName(QStringLiteral("syncValue"));
    value_->setAlignment(Qt::AlignCenter);
    ends->addWidget(early);
    ends->addWidget(value_, 1);
    ends->addWidget(late);
    layout->addLayout(ends);

    state_ = new QLabel;
    state_->setObjectName(QStringLiteral("syncState"));
    state_->setProperty("role", "muted");
    state_->setWordWrap(true);
    layout->addWidget(state_);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    auto *zero = buttons->addButton(tr("Reset to 0"), QDialogButtonBox::ResetRole);
    connect(zero, &QPushButton::clicked, this, [this] { slider_->setValue(0); });
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    const auto show = [this](int ms) { value_->setText(tr("%1 ms").arg(ms > 0 ? QStringLiteral("+%1").arg(ms) : QString::number(ms))); };
    connect(slider_, &QSlider::valueChanged, this, show);
    connect(slider_, &QSlider::valueChanged, this, &SyncDialog::moved);
    show(0);
    setFollowing(false);

    consolelog::watch(&player_);
    player_.setStandardOutputFile(QProcess::nullDevice());
    player_.setStandardErrorFile(QProcess::nullDevice());
    const auto silent = [this] { state_->setText(tr("The click could not be played. It needs pacat (PulseAudio tools).")); following_ = -2; };
    connect(&player_, &QProcess::started, this, &SyncDialog::feed);
    connect(&player_, &QProcess::bytesWritten, this, &SyncDialog::feed);
    connect(&player_, &QProcess::errorOccurred, this, silent);
    connect(&player_, &QProcess::finished, this, silent);
    const QString tool = QStandardPaths::findExecutable(QStringLiteral("pacat"));
    if (tool.isEmpty()) silent();
    else player_.start(tool, {QStringLiteral("--playback"), QStringLiteral("--raw"), QStringLiteral("--format=s16le"),
                              QStringLiteral("--rate=48000"), QStringLiteral("--channels=2"), QStringLiteral("--latency-msec=60"),
                              QStringLiteral("--client-name=Centurion"), QStringLiteral("--stream-name=Click")}, QIODevice::WriteOnly);
}

SyncDialog::~SyncDialog() {
    disconnect(&player_, nullptr, this, nullptr);
    if (player_.state() == QProcess::NotRunning) return;
    player_.kill();
    player_.waitForFinished(500);
}

void SyncDialog::setOutput(const QString &title, int offset) {
    output_->setText(title.isEmpty() ? tr("The setting applies to every output.") : tr("Output: %1. The setting is kept for this output alone.").arg(title));
    slider_->setValue(offset);
}

void SyncDialog::setFollowing(bool following) {
    if (following_ == -2 || following_ == int(following)) return;
    following_ = following;
    state_->setText(following ? tr("The light follows the click.") : tr("Waiting for the light to find the click…"));
}

// The pipe takes what the sound server has not played yet; one more round is kept ready behind it.
void SyncDialog::feed() {
    if (player_.state() == QProcess::Running && player_.bytesToWrite() < sound_.size() / 2) player_.write(sound_);
}

QByteArray SyncDialog::clicks() {
    constexpr int rate = 48000, gap = rate * 60 / ClicksPerMinute;
    QByteArray pcm(2 * gap * 2 * sizeof(qint16), '\0');
    for (int click = 0; click < 2; ++click)
        for (int i = 0; i < rate / 8; ++i) {
            // A wooden knock for the ear, and below it what the effects take for a bass drum.
            const double t = double(i) / rate, turn = 2 * std::numbers::pi * t;
            const double value = std::min(1.0, t / 0.001) * (0.35 * std::exp(-t / 0.012) * std::sin(1600 * turn) + 0.5 * std::exp(-t / 0.03) * std::sin(90 * turn));
            for (int channel = 0; channel < 2; ++channel)
                qToLittleEndian(qint16(32000 * value), pcm.data() + ((click * gap + i) * 2 + channel) * sizeof(qint16));
        }
    return pcm;
}
