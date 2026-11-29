#include "reactivelighting.h"
#include "privileged.h"
#include "simulationguard.h"

#include <QApplication>
#include <QComboBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QPixmap>
#include <QScreen>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QStandardItemModel>
#include <QWidget>
#ifdef CENTURION_SCREEN_CAPTURE
#include <QMediaCaptureSession>
#include <QScreenCapture>
#include <QVideoFrame>
#include <QVideoSink>
#endif

namespace {
bool usesAudio(lighting::LiveMode mode) {
    return mode == lighting::LiveMode::Audio || mode == lighting::LiveMode::BassBloom
        || mode == lighting::LiveMode::SoundLoom || mode == lighting::LiveMode::StereoWings
        || mode == lighting::LiveMode::CrossEcho || mode == lighting::LiveMode::VinylGroove
        || mode == lighting::LiveMode::Pendulum || mode == lighting::LiveMode::ChordGarden
        || mode == lighting::LiveMode::RhythmWeave;
}

bool usesScreen(lighting::LiveMode mode) {
    return mode == lighting::LiveMode::Screen || mode == lighting::LiveMode::ScreenEdge
        || mode == lighting::LiveMode::MotionEmbers || mode == lighting::LiveMode::StainedGlass
        || mode == lighting::LiveMode::PanCompass || mode == lighting::LiveMode::SceneCurtain
        || mode == lighting::LiveMode::InkContour || mode == lighting::LiveMode::ShadowTheatre
        || mode == lighting::LiveMode::DepthOfField;
}
}

struct ReactiveLighting::ScreenCapture {
#ifdef CENTURION_SCREEN_CAPTURE
    QMediaCaptureSession session;
    QScreenCapture capture;
    QVideoSink sink;
#endif
};

ReactiveLighting::ReactiveLighting(QObject *parent) : QObject(parent) {
    startup_.setSingleShot(true);
    stopTimer_.setSingleShot(true);
    tick_.setInterval(50);
    helper_->setStandardErrorFile(QProcess::nullDevice());
    audio_.setStandardErrorFile(QProcess::nullDevice());
    audio_.setStandardInputFile(QProcess::nullDevice());

    connect(&startup_, &QTimer::timeout, this, [this] { stop(tr("Lighting source or keyboard did not respond.")); });
    connect(&stopTimer_, &QTimer::timeout, this, [this] {
        if (helper_->state() == QProcess::NotRunning) return;
        if (stopTimer_.interval() == 1500) {
            helper_->terminate();
            stopTimer_.start(1000);
        } else {
            helper_->kill();
            status_ = tr("Keyboard restoration could not be confirmed.");
            Q_EMIT failed(status_);
            Q_EMIT changed();
        }
    });
    connect(&tick_, &QTimer::timeout, this, [this] {
        if (usesAudio(mode_) && !layout_.lamps.isEmpty()) {
            const auto block = lastAudio_.isValid() && lastAudio_.elapsed() < 250
                ? pcm_.left((pcm_.size() / lighting::AudioSampleBytes) * lighting::AudioSampleBytes)
                      .right(lighting::AudioBlockBytes) : QByteArray();
            bool hasSignal;
            submitFrame(lighting::audioFrame(layout_, block, &hasSignal, &levels_, mode_));
            if (hasSignal) lastSignal_.start();
            const QString status = lastSignal_.isValid() && lastSignal_.elapsed() < 750
                ? tr("System playback detected.") : tr("Waiting for sound from the default playback output…");
            if (status_ != status) {
                status_ = status;
                Q_EMIT changed();
            }
        } else if (usesScreen(mode_)) {
            captureScreen();
        } else if (mode_ == Mode::SpiralRainbow && effectTime_.isValid()) {
            submitFrame(lighting::effectFrame(layout_, mode_, effectTime_.elapsed() / 1000.0));
        }
    });
    connect(&audio_, &QProcess::readyReadStandardOutput, this, &ReactiveLighting::readAudio);
    connect(&audio_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (usesAudio(mode_) && error == QProcess::FailedToStart) stop(tr("Could not start the audio monitor."));
    });
    connect(&audio_, &QProcess::finished, this, [this] {
        if (usesAudio(mode_)) stop(tr("The audio monitor disconnected."));
        else Q_EMIT changed();
    });
    connect(helper_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (mode_ != Mode::Off && error == QProcess::FailedToStart) stop(tr("Could not start the lighting helper."));
    });
    connect(helper_, &QProcess::readyReadStandardOutput, this, &ReactiveLighting::readHelper);
    connect(helper_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus exitStatus) {
        readHelper();
        stopTimer_.stop();
        if (mode_ != Mode::Off && retryWithAuthorization_) {
            retryWithAuthorization_ = false;
            const QString pkexec = privileged::pkexecPath();
            if (pkexec.isEmpty()) {
                stop(tr("Live lighting requires local access to the LampArray device."));
                return;
            }
            usingPkexec_ = true;
            status_ = tr("Waiting for authorization to use live lighting…");
            startup_.start(90000);
            helper_->start(pkexec, {QStringLiteral("--disable-internal-agent"),
                                    privileged::helperPath(QStringLiteral("lighting-helper")),
                                    QStringLiteral("stream"), QStringLiteral("--layout")});
            Q_EMIT changed();
            return;
        }
        if (mode_ != Mode::Off) {
            if (usingPkexec_ && (code == 126 || code == 127))
                stop(tr("Live lighting authorization was cancelled or denied."));
            else
                stop(tr("The lighting helper disconnected."));
        }
        else if (code != 0 || exitStatus != QProcess::NormalExit) {
            if (status_.isEmpty()) {
                status_ = tr("Keyboard restoration could not be confirmed.");
                Q_EMIT failed(status_);
            }
        }
        Q_EMIT changed();
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, &ReactiveLighting::finishShutdown);
}

ReactiveLighting::~ReactiveLighting() {
    finishShutdown();
    if (helper_->state() == QProcess::NotRunning) {
        delete helper_;
    } else {
        // A helper started by pkexec cannot be killed by the GUI. Its stdin
        // has been closed, so let it exit and restore the keyboard on EOF.
        disconnect(helper_, nullptr, this, nullptr);
        connect(helper_, &QProcess::finished, helper_, &QObject::deleteLater);
    }
}

QString ReactiveLighting::audioTool() const {
    return QStandardPaths::findExecutable(QStringLiteral("parec"));
}

bool ReactiveLighting::screenAvailable() const {
    const auto platform = QGuiApplication::platformName();
    if (platform == QStringLiteral("xcb"))
        return qEnvironmentVariable("XDG_SESSION_TYPE") != QStringLiteral("wayland") && QGuiApplication::primaryScreen() != nullptr;
#ifdef CENTURION_SCREEN_CAPTURE
    return platform.startsWith(QStringLiteral("wayland"));
#else
    return false;
#endif
}

QList<QPair<ReactiveLighting::Mode, QString>> ReactiveLighting::modes() const {
    return {{Mode::Off, tr("Off")}, {Mode::Audio, tr("Audio reactive")},
            {Mode::Screen, tr("Screen color sync")}, {Mode::BassBloom, tr("Bass bloom")},
            {Mode::ScreenEdge, tr("Screen edge glow")}, {Mode::SpiralRainbow, tr("Spiral rainbow")},
            {Mode::SoundLoom, tr("Sound loom")}, {Mode::StereoWings, tr("Stereo wings")},
            {Mode::MotionEmbers, tr("Motion embers")}, {Mode::StainedGlass, tr("Stained glass")},
            {Mode::CrossEcho, tr("Cross echo")},
            {Mode::VinylGroove, tr("Vinyl groove")},
            {Mode::Pendulum, tr("Pendulum")},
            {Mode::ChordGarden, tr("Chord garden")},
            {Mode::RhythmWeave, tr("Rhythm weave")},
            {Mode::PanCompass, tr("Panoramic compass")},
            {Mode::SceneCurtain, tr("Scene curtain")},
            {Mode::InkContour, tr("Ink contour")},
            {Mode::ShadowTheatre, tr("Shadow theatre")},
            {Mode::DepthOfField, tr("Depth of field")}};
}

bool ReactiveLighting::modeAvailable(Mode mode) const {
    if (mode == Mode::Off || mode == mode_) return true;
    if (mode_ != Mode::Off)
        return (usesAudio(mode_) && usesAudio(mode)) || (usesScreen(mode_) && usesScreen(mode));
    if (usesAudio(mode)) return !audioTool().isEmpty();
    if (usesScreen(mode)) return screenAvailable();
    return true;
}

QWidget *ReactiveLighting::controls(QWidget *parent) {
    auto *row = new QWidget(parent);
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *label = new QLabel(tr("Live lighting"), row);
    auto *select = new QComboBox(row);
    label->setBuddy(select);
    for (const auto &[mode, name] : modes()) select->addItem(name, int(mode));
    select->setToolTip(tr("Audio uses the default playback monitor and requires parec. Screen capture uses the primary display on X11 and the desktop screen chooser on supported Wayland builds."));
    auto *status = new QLabel(row);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(label);
    layout->addWidget(select);
    layout->addWidget(status, 1);
    connect(select, &QComboBox::activated, this, [this, select](int index) { start(static_cast<Mode>(select->itemData(index).toInt())); });
    const auto refresh = [this, select, status] {
        const QSignalBlocker blocked(select);
        select->setCurrentIndex(select->findData(int(mode_)));
        select->setEnabled(!stopping());
        auto *items = qobject_cast<QStandardItemModel *>(select->model());
        for (int i = 0; i < select->count(); ++i)
            items->item(i)->setEnabled(modeAvailable(static_cast<Mode>(select->itemData(i).toInt())));
        status->setText(status_);
    };
    connect(this, &ReactiveLighting::changed, row, refresh);
    refresh();
    return row;
}

void ReactiveLighting::addMenuActions(QMenu *menu, const QIcon &icon) {
    auto *live = menu->addMenu(icon, tr("Live lighting"));
    for (const auto &[mode, name] : modes()) {
        auto *action = live->addAction(name, this, [this, mode] { start(mode); });
        action->setCheckable(true);
        action->setChecked(mode == mode_);
        action->setEnabled(mode != mode_ && modeAvailable(mode) && !stopping());
    }
}

void ReactiveLighting::start(Mode mode) {
    if (mode == Mode::Off) {
        if (mode_ != Mode::Off) stop({});
        return;
    }
    if (mode_ != Mode::Off || stopping()) {
        if (!stopping() && mode != mode_ && modeAvailable(mode)) {
            mode_ = mode;
            levels_ = {};
            motion_ = {};
        }
        Q_EMIT changed();
        return;
    }
    const QString parec = usesAudio(mode) ? audioTool() : QString();
    if (usesAudio(mode) && parec.isEmpty()) {
        stop(tr("Audio reactive lighting requires parec and a playback monitor."));
        return;
    }
    if (usesScreen(mode) && !screenAvailable()) {
        stop(tr("Screen color sync requires X11 or Wayland screen capture support."));
        return;
    }
    mode_ = mode;
    retryWithAuthorization_ = false;
    usingPkexec_ = false;
    status_ = tr("Starting live lighting…");
    startup_.start(usesScreen(mode) ? 90000 : 10000);
    tick_.start();
    Q_EMIT changed();
    if (mode == Mode::SpiralRainbow) {
        startHelper();
        return;
    }
    if (usesAudio(mode)) {
        audio_.start(parec, {QStringLiteral("--device=@DEFAULT_MONITOR@"), QStringLiteral("--raw"),
                            QStringLiteral("--format=s16le"), QStringLiteral("--rate=48000"),
                            QStringLiteral("--channels=%1").arg(lighting::AudioChannels), QStringLiteral("--latency-msec=25")}, QIODevice::ReadOnly);
        return;
    }
#ifdef CENTURION_SCREEN_CAPTURE
    if (QGuiApplication::platformName().startsWith(QStringLiteral("wayland"))) {
        if (!screen_) {
            screen_ = std::make_unique<ScreenCapture>();
            screen_->session.setScreenCapture(&screen_->capture);
            screen_->session.setVideoSink(&screen_->sink);
            connect(&screen_->capture, &QScreenCapture::errorOccurred, this, [this](QScreenCapture::Error, const QString &error) {
                if (usesScreen(mode_)) stop(tr("Screen capture unavailable: %1").arg(error));
            });
            connect(&screen_->capture, &QScreenCapture::activeChanged, this, [this](bool active) {
                if (!active && usesScreen(mode_)) stop(tr("Screen capture ended."));
            });
            connect(&screen_->sink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
                if (!usesScreen(mode_) || !frame.isValid() || (screenRate_.isValid() && screenRate_.elapsed() < 100)) return;
                screenRate_.start();
                screenImage(frame.toImage());
            });
        }
        screen_->capture.start();
    }
#endif
}

void ReactiveLighting::startHelper() {
    if (helper_->state() != QProcess::NotRunning || mode_ == Mode::Off) return;
    startup_.start(10000);
    helper_->start(privileged::helperPath(QStringLiteral("lighting-helper")),
                  {QStringLiteral("stream"), QStringLiteral("--layout")});
}

void ReactiveLighting::readHelper() {
    reply_.append(helper_->readAllStandardOutput());
    constexpr qsizetype maxReply = 65536;
    while (true) {
        const qsizetype newline = reply_.indexOf('\n');
        if (newline < 0) break;
        if (newline > maxReply) {
            reply_.clear();
            if (mode_ != Mode::Off) stop(tr("The lighting helper returned an invalid lamp layout."));
            return;
        }
        const auto reply = QJsonDocument::fromJson(reply_.left(newline)).object();
        reply_.remove(0, newline + 1);
        if (mode_ == Mode::Off) {
            if (!reply.value("ok").toBool() && status_.isEmpty()) {
                status_ = tr("Keyboard restoration could not be confirmed.");
                Q_EMIT failed(status_);
                Q_EMIT changed();
            }
            continue;
        }
        if (!reply.value("ok").toBool()) {
            if (reply.value("denied").toBool() && layout_.lamps.isEmpty() && !usingPkexec_
                && !simulationguard::active.load() && !qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) {
                retryWithAuthorization_ = true;
                continue;
            }
            const auto error = reply.value("error").toString();
            stop(reply.value("denied").toBool() ? tr("Live lighting requires local access to the LampArray device.")
                 : error.isEmpty() ? tr("The lighting helper returned an invalid lamp layout.")
                                   : tr("Lighting helper: %1").arg(error));
            continue;
        }
        if (reply.value("streaming").toBool()) {
            layout_ = lighting::streamLayout(reply);
            if (layout_.lamps.isEmpty()) stop(tr("The lighting helper returned an invalid lamp layout."));
            else {
                startup_.stop();
                if (mode_ == Mode::SpiralRainbow) effectTime_.start();
                status_.clear();
                Q_EMIT changed();
            }
        }
    }
    if (reply_.size() > maxReply) {
        reply_.clear();
        if (mode_ != Mode::Off) stop(tr("The lighting helper returned an invalid lamp layout."));
    }
}

void ReactiveLighting::readAudio() {
    const auto bytes = audio_.readAllStandardOutput();
    if (!usesAudio(mode_) || bytes.isEmpty()) return;
    pcm_.append(bytes);
    const auto overflow = pcm_.size() - lighting::AudioBlockBytes;
    if (overflow > 0) pcm_.remove(0, (overflow / lighting::AudioSampleBytes) * lighting::AudioSampleBytes);
    lastAudio_.start();
    if (pcm_.size() >= lighting::AudioBlockBytes) startHelper();
}

void ReactiveLighting::captureScreen() {
    if (QGuiApplication::platformName() == QStringLiteral("xcb") &&
        (!screenRate_.isValid() || screenRate_.elapsed() >= 100)) {
        screenRate_.start();
        auto *screen = QGuiApplication::primaryScreen();
        const QImage image = screen ? screen->grabWindow(0).toImage() : QImage{};
        if (image.isNull()) { stop(tr("Screen capture ended.")); return; }
        screenImage(image);
    }
    if (layout_.lamps.isEmpty() || captured_.isNull() || helper_->bytesToWrite() != 0
        || (lastFrame_.isValid() && lastFrame_.elapsed() < layout_.intervalMs)) return;
    const auto frame = lighting::screenFrame(layout_, captured_, mode_, &motion_);
    // Keep the last capture so embers can cool even when the desktop stops producing frames.
    const bool animated = mode_ == Mode::MotionEmbers || mode_ == Mode::PanCompass || mode_ == Mode::SceneCurtain;
    if (submitFrame(frame) && !animated) captured_ = {};
}

void ReactiveLighting::screenImage(const QImage &image) {
    if (image.isNull()) return;
    captured_ = image.scaled(64, 36, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    startHelper();
}

bool ReactiveLighting::submitFrame(const QByteArray &frame) {
    if (frame == previousFrame_) return true;
    if (helper_->state() != QProcess::Running || helper_->bytesToWrite() != 0 ||
        (lastFrame_.isValid() && lastFrame_.elapsed() < layout_.intervalMs)) return false;
    if (helper_->write(frame) == frame.size()) {
        previousFrame_ = frame;
        lastFrame_.start();
        return true;
    }
    return false;
}

void ReactiveLighting::stop(const QString &status) {
    mode_ = Mode::Off;
    status_ = status;
    startup_.stop();
    tick_.stop();
    layout_ = {};
    pcm_.clear();
    captured_ = {};
    previousFrame_.clear();
    reply_.clear();
    screenRate_.invalidate();
    lastFrame_.invalidate();
    lastAudio_.invalidate();
    lastSignal_.invalidate();
    effectTime_.invalidate();
    levels_ = {};
    motion_ = {};
#ifdef CENTURION_SCREEN_CAPTURE
    if (screen_) screen_->capture.stop();
#endif
    if (audio_.state() != QProcess::NotRunning) audio_.kill();
    if (helper_->state() != QProcess::NotRunning && !stopTimer_.isActive()) {
        helper_->closeWriteChannel();
        stopTimer_.start(1500);
    }
    if (!status_.isEmpty()) Q_EMIT failed(status_);
    Q_EMIT changed();
}

void ReactiveLighting::finishShutdown() {
    if (mode_ != Mode::Off) stop({});
    if (helper_->state() != QProcess::NotRunning && !helper_->waitForFinished(1000) && !usingPkexec_) {
        helper_->terminate();
        if (!helper_->waitForFinished(1000)) {
            helper_->kill();
            helper_->waitForFinished(1000);
        }
    }
    if (audio_.state() != QProcess::NotRunning) audio_.waitForFinished(1000);
}
