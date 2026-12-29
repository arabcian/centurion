#include "soundsource.h"
#include "consolelog.h"
#include "lightingframes.h"
#include "soundring.h"
#ifdef CENTURION_NATIVE_PIPEWIRE
#include "pipewiresound.h"
#endif

#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <algorithm>
#include <utility>

namespace {
QString parecPath() { return QStandardPaths::findExecutable(QStringLiteral("parec")); }

// PulseAudio notes its process id where PipeWire's stand-in for it does too. PipeWire may run beside it for the screen alone.
[[maybe_unused]] bool pulseAudioRuns() {
    QFile pid(qEnvironmentVariable("XDG_RUNTIME_DIR") + QStringLiteral("/pulse/pid"));
    if (!pid.open(QIODevice::ReadOnly)) return false;
    bool ok = false;
    const int id = pid.readLine(32).trimmed().toInt(&ok);
    QFile name(QStringLiteral("/proc/%1/comm").arg(id));
    return ok && name.open(QIODevice::ReadOnly) && name.readLine(32).trimmed() == "pulseaudio";
}
}

#ifdef CENTURION_NATIVE_PIPEWIRE
class SoundSource::Native : public PipeWireSound {};
#else
class SoundSource::Native {};
#endif

SoundSource::SoundSource(QObject *parent) : QObject(parent) {
    consolelog::watch(&parec_);
    parec_.setStandardErrorFile(QProcess::nullDevice());
    parec_.setStandardInputFile(QProcess::nullDevice());
    connect(&parec_, &QProcess::readyReadStandardOutput, this, &SoundSource::readParec);
    connect(&parec_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && std::exchange(wanted_, false)) Q_EMIT lost(false);
    });
    connect(&parec_, &QProcess::finished, this, [this] {
        if (std::exchange(reopen_, false)) open();
        else if (std::exchange(wanted_, false)) Q_EMIT lost(true);
        else Q_EMIT stopped();
    });
}

SoundSource::~SoundSource() {
    parec_.disconnect(this);
}

bool SoundSource::native() {
#ifdef CENTURION_NATIVE_PIPEWIRE
    if (qEnvironmentVariable("CENTURION_AUDIO_BACKEND") == QStringLiteral("parec")) return false;
    const QString server = qEnvironmentVariable("PIPEWIRE_REMOTE", QStringLiteral("pipewire-0"));
    const QString directory = qEnvironmentVariable("PIPEWIRE_RUNTIME_DIR", qEnvironmentVariable("XDG_RUNTIME_DIR"));
    return QFileInfo::exists(server.startsWith(QLatin1Char('/')) ? server : directory + QLatin1Char('/') + server)
        && !pulseAudioRuns();
#else
    return false;
#endif
}

bool SoundSource::mayAppear() {
#ifdef CENTURION_NATIVE_PIPEWIRE
    return qEnvironmentVariable("CENTURION_AUDIO_BACKEND") != QStringLiteral("parec");
#else
    return false;
#endif
}

bool SoundSource::available() { return native() || !parecPath().isEmpty(); }

bool SoundSource::running() const { return native_ || parec_.state() != QProcess::NotRunning; }

void SoundSource::start() {
    if (wanted_) return;
    wanted_ = true;
    open();
}

void SoundSource::setInput(Input input) {
    if (std::exchange(input_, input) == input || !wanted_) return;
    native_.reset();
    if (parec_.state() == QProcess::NotRunning) return open();
    reopen_ = true;
    parec_.kill();
}

void SoundSource::open() {
    ready_ = resting_ = false;
    pcm_.clear();
    room_ = {};
#ifdef CENTURION_NATIVE_PIPEWIRE
    if (native()) {
        auto sound = std::make_unique<Native>();
        sound->ready = [this] {
            ready_ = true;
            Q_EMIT ready();
        };
        sound->heard = [this] { Q_EMIT heard(); };
        // Called from the event loop, never from within the object that is deleted here.
        sound->ended = [this] {
            native_.release()->deleteLater();
            if (!ready_ && !parecPath().isEmpty()) return startParec();
            wanted_ = false;
            Q_EMIT lost(ready_);
        };
        if (sound->start(input_ == Input::Microphone)) {
            native_ = std::move(sound);
            return;
        }
    }
#endif
    startParec();
}

void SoundSource::startParec() {
    // 12 ms, so that a drum hit between two frames is heard in time.
    parec_.start(parecPath(), {input_ == Input::Microphone ? QStringLiteral("--device=@DEFAULT_SOURCE@") : QStringLiteral("--device=@DEFAULT_MONITOR@"), QStringLiteral("--raw"),
                               QStringLiteral("--format=s16le"), QStringLiteral("--rate=%1").arg(lighting::AudioRate),
                               QStringLiteral("--channels=%1").arg(lighting::AudioChannels), QStringLiteral("--latency-msec=12")},
                 QIODevice::ReadOnly);
}

void SoundSource::stop() {
    wanted_ = reopen_ = false;
    native_.reset();
    pcm_.clear();
    if (parec_.state() != QProcess::NotRunning) parec_.kill();
}

void SoundSource::waitForEnd(int ms) {
    if (parec_.state() != QProcess::NotRunning) parec_.waitForFinished(ms);
}

void SoundSource::readParec() {
    const QByteArray bytes = parec_.readAllStandardOutput();
    if (!wanted_ || reopen_ || bytes.isEmpty()) return;
    pcm_.append(bytes);
    // A drum hit between two frames counts, so what no frame has taken yet is kept.
    constexpr qsizetype most = lighting::AudioRate / 4 * lighting::AudioSampleBytes;
    if (const auto over = pcm_.size() - most; over > 0)
        pcm_.remove(0, (over + lighting::AudioSampleBytes - 1) / lighting::AudioSampleBytes * lighting::AudioSampleBytes);
    if (!ready_ && pcm_.size() >= lighting::AudioBlockBytes) {
        ready_ = true;
        Q_EMIT ready();
    }
    if (!resting_) Q_EMIT arrived();
    else if (lighting::audible(bytes.constData(), bytes.size(), gate())) {
        resting_ = false;
        Q_EMIT heard();
    }
}

QByteArray SoundSource::cleaned(QByteArray pcm) {
    if (input_ == Input::Microphone) room_.clean(pcm);
    return pcm;
}

// How loud a sample is that ends the rest.
int SoundSource::gate() const {
    return input_ == Input::Microphone ? std::max(lighting::SilenceGate, int(32768 * room_.threshold())) : lighting::SilenceGate;
}

QByteArray SoundSource::take() {
#ifdef CENTURION_NATIVE_PIPEWIRE
    if (native_) return cleaned(native_->take());
#endif
    const auto whole = pcm_.size() - pcm_.size() % lighting::AudioSampleBytes;
    QByteArray out = pcm_.first(whole);
    pcm_.remove(0, whole);
    return cleaned(std::move(out));
}

void SoundSource::rest(bool on) {
    resting_ = on;
#ifdef CENTURION_NATIVE_PIPEWIRE
    if (native_) native_->listenFor(on ? gate() : 0);
#endif
}
