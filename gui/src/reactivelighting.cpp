#include "reactivelighting.h"
#include "reactivelighting_p.h"
#include "lighting.h"
#include "consolelog.h"
#include "lightingaccess.h"
#include "privileged.h"
#include "screenpicture.h"
#include "scenes.h"
#include "screenportal.h"
#include "simulationguard.h"
#include "soundoutput.h"
#include "syncdialog.h"
#include "soundeffects.h"

#include <QDBusConnection>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QScreen>
#include <QWidget>
#include <utility>
#include <algorithm>
#include <cmath>
#include <iterator>
#ifdef CENTURION_SCREEN_CAPTURE
#include <QMediaCaptureSession>
#include <QScreenCapture>
#include <QVideoFrame>
#include <QVideoSink>
#endif

using namespace livelighting;

namespace {
/// The lamp layout of the last live stream, so the previews show the keyboard before the next one starts.
constexpr auto LayoutKey = "lighting/lamp_layout";
constexpr auto SavedModeKey = "lighting/live_mode";
/// Stream brightness (0-8) saved with the effect it set; absent = full brightness.
constexpr auto SavedBrightnessKey = "lighting/live_brightness";

QRgb savedColor(const char *key, QRgb fallback) {
    const QColor c(guiSettings().value(QLatin1String(key)).toString());
    return c.isValid() ? c.rgb() : fallback;
}

// The sound server or capture portal can still be starting when lighting is unlocked.
// It gets this many more tries, this far apart, before the failure is reported.
constexpr int RestoreRetries = 5;
constexpr int RestoreDelayMs = 1000, RestoreRetryMs = 3000;
// A running effect that lost its keyboard or sound source is tried again after these delays, then given up.
constexpr int RecoverDelaysMs[] = {2000, 5000, 10000};
constexpr int RecoverTries = int(std::size(RecoverDelaysMs));
// A stream that ran this long was a working one: losing it later gets all tries again.
constexpr int RecoverResetMs = 30000;
// A frame may go out this much before the controller's interval has passed: the helper holds it
// until the controller is ready, while waiting for the next timer tick would cost a whole interval.
constexpr int FrameSlackMs = 4;
// SoundEar::Lead without what it assumes for the wait for a frame (48 ms) and for sending one (66 ms): capturing the
// sound and the controller's own share. A frame on a beat does not wait, and the helper measures how long it takes.
constexpr double CaptureSeconds = 0.056;
// The light against the sound (ms) is saved under the name of the output.
QString syncKey(const QString &output) {
    return QStringLiteral("lighting/sync/") + (output.isEmpty() ? QStringLiteral("any") : QString(output).replace('/', '_'));
}
// So long without sound, and the effect rests until something plays.
constexpr double RestAfterSeconds = 10;
// How often a running effect looks where the power comes from ("Save power on battery").
constexpr int BatteryReadMs = 10000;
// `streamSession_` of a launch restore's helper: no lighting access session authorized it, and it needs no start signal.
constexpr quint64 RestoreSession = ~quint64(0);

#ifdef CENTURION_SCREEN_CAPTURE
constexpr bool QtScreenCapture = true;
#else
constexpr bool QtScreenCapture = false;
#endif

// On Wayland the portal client is preferred: it remembers the screen choice, which Qt's QScreenCapture
// cannot. CENTURION_SCREEN_BACKEND=qt keeps Qt's own capture (where it is built in) instead.
bool portalCapture() {
    return waylandSession() && qEnvironmentVariable("CENTURION_SCREEN_BACKEND") != QStringLiteral("qt")
        && ScreenPortal::toolFound();
}

// Qt's own capture works only where Qt itself runs on Wayland (not offscreen, not XWayland).
bool qtCaptureUsable() {
    return QtScreenCapture && QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
}
}

struct ReactiveLighting::ScreenCapture {
#ifdef CENTURION_SCREEN_CAPTURE
    QMediaCaptureSession session;
    QScreenCapture capture;
    QVideoSink sink;
    QVideoFrame pending;
#endif
};

ReactiveLighting::ReactiveLighting(LightingAccess &access, QObject *parent)
    : QObject(parent), access_(access), sources_(new LightingSources(this)),
      resource_(new ResourceReactive(access, *sources_, this)), sound_(new SoundSource(this)), songs_(new SongWatch(this)),
      output_(new SoundOutput(this)),
      rotateColors_(guiSettings().value(QLatin1String(RotateColorsKey), true).toBool()),
      // Screen effects show the picture's own colours, unless the user had chosen rotation for every effect.
      rotateScreen_(guiSettings().value(QLatin1String(RotateScreenKey),
                                        guiSettings().value(QLatin1String(RotateColorsKey), false)).toBool()),
      saveOnBattery_(guiSettings().value(QLatin1String(SaveOnBatteryKey), false).toBool()) {
    rearOnly_ = guiSettings().value(QLatin1String(LiveAreaKey)).toString() == QStringLiteral("rear");
    lettersColor_ = savedColor(LettersKey, lettersColor_);
    wasdColor_ = savedColor(WasdKey, wasdColor_);
    previewLayout_ = lighting::streamLayout(QJsonDocument::fromJson(guiSettings().value(QLatin1String(LayoutKey)).toByteArray()).object());
    // The Resource Reactive page previews the stream's frames while that effect is on the keyboard.
    connect(this, &ReactiveLighting::changed, resource_, [this] {
        resource_->setRunning(mode_ == Mode::ResourceReactive && !layout_.lamps.isEmpty());
    });
    startup_.setSingleShot(true);
    stopTimer_.setSingleShot(true);
    restore_.setSingleShot(true);
    beat_.setSingleShot(true);
    beat_.setTimerType(Qt::PreciseTimer);
    connect(&beat_, &QTimer::timeout, this, [this] {
        if (usesAudio(mode_)) renderAudio(true);
        else if (lighting::hearsSound(mode_)) renderScreen(true);
    });
    connect(output_, &SoundOutput::changed, this, [this] {
        offset_.reset();
        if (sync_) sync_->setOutput(output_->title(), syncOffset());
    });
    tick_.setTimerType(Qt::PreciseTimer);
    tick_.setInterval(25);
    consolelog::watch(helper_);
    helper_->setStandardErrorFile(QProcess::nullDevice());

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
    connect(&restore_, &QTimer::timeout, this, [this] {
        if (restoreAttempts_ <= 0 || mode_ != Mode::Off) return;
        if (stopping()) {
            restore_.start(500);  // the previous attempt's helper is still putting the keyboard back
            return;
        }
        --restoreAttempts_;
        if (recovering_) ++recoverTries_;
        restoreStart_ = true;
        start(saved_);
        restoreStart_ = false;
    });
    connect(&access_, &LightingAccess::changed, this, [this] {
        if (!access_.granted()) {
            restore_.stop();
            // Once start has been sent, the helper may already have dropped its
            // privileges. Let its bounded startup handshake finish before deciding.
            if (mode_ != Mode::Off && !userStream_ && !restoreStream_ && (!streamSession_ || !layout_.lamps.isEmpty())) stop({});
            if (restoreAttempts_ > 0) status_ = tr("Unlock keyboard lighting to resume the saved effect.");
        } else if (restoreAttempts_ > 0 && mode_ == Mode::Off && !restore_.isActive()) {
            status_ = tr("Starting the saved live lighting effect…");
            restore_.start(RestoreDelayMs);
        }
        Q_EMIT changed();
    });
    // Emitted before Qt deletes the screen: a picture of it may still be on its way.
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this] { grabs_.waitForDone(); });
    // The tick draws the frames. Sound that PipeWire delivers waits for it; parec's draws one as soon as it arrives.
    connect(&tick_, &QTimer::timeout, this, [this] {
        if (usesAudio(mode_)) renderAudio();
        else if (usesScreen(mode_)) captureScreen();
        else if (mode_ == Mode::ResourceReactive && frameDue()) {
            lastRender_.start();
            submitFrame(resource_->compose());
        }
    });
    connect(sound_, &SoundSource::ready, this, [this] {
        if (usesAudio(mode_)) startHelper();
    });
    connect(sound_, &SoundSource::arrived, this, [this] {
        if (usesAudio(mode_)) renderAudio();  // a screen effect takes the samples with its next frame
    });
    connect(sound_, &SoundSource::heard, this, &ReactiveLighting::wake);
    connect(sound_, &SoundSource::lost, this, [this](bool started) {
        if (usesAudio(mode_)) {
            if (started) recover(tr("The audio monitor disconnected."));
            else stop(tr("Could not start the audio monitor."));
        } else {
            // A screen effect that hears sound keeps its picture; the monitor is started again, a few times.
            if (usesScreen(mode_) && lighting::hearsSound(mode_)) {
                if (monitorRetries_ > 0) { --monitorRetries_; QTimer::singleShot(MonitorRetryMs, this, &ReactiveLighting::syncMonitor); }
                else status_ = tr("The audio monitor disconnected. The effect follows the screen only.");
            }
            Q_EMIT changed();
        }
        startPending();
    });
    connect(sound_, &SoundSource::stopped, this, [this] {
        Q_EMIT changed();
        startPending();
    });
    // The players speak of what the computer plays, not of what the microphone hears.
    connect(songs_, &SongWatch::songChanged, this, [this] {
        if (sound_->input() == SoundSource::Input::Playback) levels_.newSong();
    });
    connect(songs_, &SongWatch::paused, this, [this](bool on) {
        levels_.paused = on && sound_->input() == SoundSource::Input::Playback;
        pausedAt_.start();
    });
    // Any choice may change the calm picture of an effect at rest.
    connect(this, &ReactiveLighting::changed, this, &ReactiveLighting::wake);
    connect(helper_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (mode_ != Mode::Off && error == QProcess::FailedToStart) stop(tr("Could not start the lighting helper."));
    });
    connect(helper_, &QProcess::readyReadStandardOutput, this, &ReactiveLighting::readHelper);
    connect(helper_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus exitStatus) {
        readHelper();
        stopTimer_.stop();
        if (mode_ != Mode::Off) {
            if (restoreStream_ && restoreAttempts_ > 0 && (code == 126 || code == 127)) {
                // Not authorized (dialog dismissed, not allowed): the saved effect waits for the unlock instead.
                stop({});
                status_ = tr("Unlock keyboard lighting to resume the saved effect.");
            } else if ((!streamSession_ || restoreStream_) && (code == 126 || code == 127)) {
                restoreAttempts_ = 0;
                stop(tr("Live lighting authorization was cancelled or denied."));
            } else {
                recover(tr("The lighting helper disconnected."));
            }
        }
        else if (streamSession_ && (code != 0 || exitStatus != QProcess::NormalExit)) {
            if (status_.isEmpty()) {
                status_ = tr("Keyboard restoration could not be confirmed.");
                Q_EMIT failed(status_);
            }
        }
        Q_EMIT changed();
        startPending();
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, &ReactiveLighting::finishShutdown);
    QDBusConnection::systemBus().connect(QStringLiteral("org.freedesktop.login1"), QStringLiteral("/org/freedesktop/login1"),
                                         QStringLiteral("org.freedesktop.login1.Manager"), QStringLiteral("PrepareForSleep"), this,
                                         SLOT(prepareForSleep(bool)));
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

bool ReactiveLighting::screenAvailable() const {
    const auto platform = QGuiApplication::platformName();
    if (platform == QStringLiteral("xcb") && qEnvironmentVariable("XDG_SESSION_TYPE") != QStringLiteral("wayland"))
        return QGuiApplication::primaryScreen() != nullptr;
    if (portalCapture() && pipewire_ != Plugin::Missing) return true;
    return qtCaptureUsable();
}

// Before a screen effect replaces anything on Wayland: is the portal client's GStreamer element there?
// True while that is being checked (the effect starts from the answer, unless another choice came first).
bool ReactiveLighting::awaitPortalCheck(Mode mode, bool choice, bool fromScene) {
    if (!usesScreen(mode) || !portalCapture() || pipewire_ == Plugin::Found || pipewire_ == Plugin::Missing) return false;
    probeFor_ = mode;
    probeChoice_ = choice;
    probeScene_ = fromScene;
    status_ = tr("Checking screen capture support…");
    Q_EMIT changed();
    if (pipewire_ == Plugin::Checking) return true;
    pipewire_ = Plugin::Checking;
    ScreenPortal::checkPlugin(this, [this](bool found) {
        const Mode wanted = std::exchange(probeFor_, Mode::Off);
        // Another choice came in meanwhile: the answer is dropped and starts nothing.
        if (wanted == Mode::Off) {
            pipewire_ = Plugin::Unknown;
            return;
        }
        pipewire_ = found ? Plugin::Found : Plugin::Missing;
        if (!screenAvailable()) {
            // The running effect and the saved choice stay as they are.
            if (!probeChoice_) restoreAttempts_ = 0;
            status_ = tr("Screen capture on Wayland needs the GStreamer PipeWire plugin (pipewiresrc).");
            // A scene's request ends here: report it like a stream that failed to start.
            if (std::exchange(probeScene_, false)) Q_EMIT failed(status_);
            Q_EMIT changed();
            return;
        }
        status_.clear();
        const bool fromSceneRequest = std::exchange(probeScene_, false);
        if (probeChoice_) {
            select(wanted, fromSceneRequest);
        } else {
            restoreStart_ = !fromSceneRequest;
            start(wanted, fromSceneRequest);
            restoreStart_ = false;
        }
        Q_EMIT changed();
    });
    return true;
}

// Whether this computer can run the effect at all. Switching between effects that need another input
// (audio, screen, Resource Reactive) stops the running one first (select, startPending).
bool ReactiveLighting::modeAvailable(Mode mode) const {
    if (mode == Mode::Off || mode == mode_) return true;
    if (usesAudio(mode)) return SoundSource::available();
    if (usesScreen(mode)) return screenAvailable();
    return true;
}

bool ReactiveLighting::canSelect(Mode mode) const {
    if (stopping()) return mode == Mode::Off && (pending_ != Mode::Off || probeFor_ != Mode::Off || restoreAttempts_ > 0);
    if (mode == Mode::Off && (mode_ != Mode::Off || restoreAttempts_ > 0 || probeFor_ != Mode::Off)) return true;
    return access_.granted() && modeAvailable(mode);
}

void ReactiveLighting::openSync(QWidget *parent) {
    if (sync_ || !usesAudio(mode_) || layout_.lamps.isEmpty()) return;
    sync_ = new SyncDialog(parent);
    sync_->setAttribute(Qt::WA_DeleteOnClose);
    offset_ = syncOffset();
    sync_->setOutput(output_->title(), *offset_);
    // Whatever played before says nothing about the click.
    levels_ = {};
    connect(sync_, &SyncDialog::moved, this, [this](int offset) { offset_ = offset; });
    connect(this, &ReactiveLighting::frameShown, sync_, [this] { if (sync_) sync_->setFollowing(levels_.ear.locked()); });
    connect(sync_, &QDialog::finished, this, [this](int result) {
        if (result == QDialog::Accepted && offset_)
            guiSettings().setValue(syncKey(output_->name()), *offset_);
        offset_.reset();
        sync_ = nullptr;
        levels_ = {};
        wake();
    });
    sync_->open();
}

void ReactiveLighting::restoreSaved() {
    // Fixture shells, profile training and screenshot runs never drive the keyboard on their own.
    if (simulationguard::active.load() || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")
        || qEnvironmentVariableIsSet("CENTURION_SCREENSHOT")) return;
    const QString name = guiSettings().value(QLatin1String(SavedModeKey)).toString();
    const auto *saved = liveEffect(name);
    if (!saved || saved->mode == Mode::Off || mode_ != Mode::Off) return;
    saved_ = saved->mode;
    // The brightness the effect last streamed with comes back with it. A scene applied at login selects its own
    // effect afterwards (select() cancels this pending restore, or replaces the restored stream): the scene wins.
    bool ok = false;
    const int brightness = guiSettings().value(QLatin1String(SavedBrightnessKey)).toInt(&ok);
    savedBrightness_ = ok && brightness >= 0 && brightness < lighting::MAX_BRIGHTNESS ? brightness : -1;
    restoreAttempts_ = RestoreRetries + 1;
    // No unlock needed: only the stream is authorized (startHelper). Where pkexec refuses it, the effect
    // waits for the unlock (the helper's finished handler).
    status_ = tr("Starting the saved live lighting effect…");
    restore_.start(RestoreDelayMs);
    Q_EMIT changed();
}

QList<QPair<QString, QString>> ReactiveLighting::sceneModes() const {
    QList<QPair<QString, QString>> out;
    for (const auto &effect : liveEffects()) out.append(qMakePair(QString::fromLatin1(effect.id), effect.title()));
    return out;
}

QString ReactiveLighting::streamingMode() const {
    if (mode_ == Mode::Off || layout_.lamps.isEmpty()) return {};
    return QString::fromLatin1(liveEffect(mode_).id);
}

QString ReactiveLighting::requestedMode() const {
    const Mode mode = shownMode();
    if (mode == Mode::Off) return {};
    return QString::fromLatin1(liveEffect(mode).id);
}

QString ReactiveLighting::captureInput(const QString &id) {
    const auto *effect = liveEffect(id);
    if (!effect) return {};
    return usesScreen(effect->mode) ? QStringLiteral("screen") : usesAudio(effect->mode) ? QStringLiteral("audio") : QString();
}

bool ReactiveLighting::selectSceneMode(const QString &id, QString *error, int brightness) {
    auto reject = [error](const QString &reason) {
        if (error) *error = reason;
        return false;
    };
    if (simulationguard::active.load() || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")
        || qEnvironmentVariableIsSet("CENTURION_SCREENSHOT"))
        return reject(tr("Live lighting is disabled in simulation or training."));
    const auto *effect = liveEffect(id);
    if (!effect) return reject(tr("Unknown live effect: %1").arg(id));
    const Mode mode = effect->mode;
    if (!modeAvailable(mode))
        return reject(usesAudio(mode) ? tr("Sound effects need PipeWire or parec.")
                                      : tr("Screen capture support is unavailable."));
    if (mode != Mode::Off && mode != mode_ && privileged::pkexecPath().isEmpty())
        return reject(tr("Live lighting requires pkexec to authorize the keyboard stream."));
    requestedBrightness_ = std::clamp(brightness, -1, lighting::MAX_BRIGHTNESS);
    select(mode, true);
    return true;
}

// A scene can request a stream like launch restore. Only the helper authorizes
// device access. This never grants a LightingAccess session for stored settings.
void ReactiveLighting::select(Mode mode, bool fromScene) {
    if (!fromScene && !canSelect(mode)) return;
    restore_.stop();
    restoreAttempts_ = 0;
    recovering_ = false;
    recoverTries_ = 0;
    pending_ = Mode::Off;
    pendingScene_ = false;
    probeFor_ = Mode::Off;  // a later choice wins over one still waiting for the capture check
    if (mode != mode_ && awaitPortalCheck(mode, true, fromScene)) return;
    if (fromScene && stopping() && mode != Mode::Off) {
        pending_ = mode;
        pendingScene_ = true;
        Q_EMIT changed();
        return;
    }
    // Another input: the running effect stops (the keyboard gets its stored effect back for a moment) and
    // the new one starts once the helper has exited.
    const bool sameInput = (usesAudio(mode_) && usesAudio(mode)) || (usesScreen(mode_) && usesScreen(mode));
    if (mode != Mode::Off && mode_ != Mode::Off && mode != mode_ && !sameInput) {
        pending_ = mode;
        pendingScene_ = fromScene;
        stop({});
        status_ = tr("Switching to %1…").arg(liveEffect(mode).title());
        Q_EMIT changed();
        startPending();  // nothing to wait for when the helper had not started yet
        return;
    }
    start(mode, fromScene);
    if (mode == Mode::Off) {
        status_.clear();  // of a pending restore, switch or capture check, or an earlier failure
        Q_EMIT changed();
    }
    if (mode == mode_ && (mode == Mode::Off || !layout_.lamps.isEmpty())) remember(mode);
}

void ReactiveLighting::startPending() {
    if (pending_ == Mode::Off || stopping() || mode_ != Mode::Off) return;
    const Mode mode = pending_;
    pending_ = Mode::Off;
    const bool fromScene = std::exchange(pendingScene_, false);
    if (!fromScene && !access_.granted()) {
        status_.clear();
        Q_EMIT changed();
        return;
    }
    start(mode, fromScene);
}

void ReactiveLighting::remember(Mode mode) {
    auto settings = guiSettings();
    settings.setValue(QLatin1String(SavedModeKey), QLatin1String(liveEffect(mode).id));
    // Saved together, so a restart restores the effect as it last streamed (a scene's dimmed stream included).
    if (mode != Mode::Off && streamBrightness_ >= 0 && streamBrightness_ < lighting::MAX_BRIGHTNESS)
        settings.setValue(QLatin1String(SavedBrightnessKey), streamBrightness_);
    else settings.remove(QLatin1String(SavedBrightnessKey));
}

void ReactiveLighting::start(Mode mode, bool fromScene) {
    if (mode == Mode::Off) {
        probeFor_ = Mode::Off;
        streamBrightness_ = -1;  // Off ends the choice: the next effect starts at full brightness
        if (mode_ != Mode::Off) stop({});
        return;
    }
    // Launch restore and scene selection can use stream-only authorization.
    if ((!access_.granted() && !restoreStart_ && !fromScene) || simulationguard::active.load()
        || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) return;
    // Another effect chosen by hand keeps the brightness. Resource Reactive has no control to raise it again: full.
    const int brightness = fromScene ? requestedBrightness_ : restoreStart_ ? savedBrightness_
        : mode == Mode::ResourceReactive ? -1 : streamBrightness_;
    if (mode_ != Mode::Off || stopping()) {
        if (!stopping() && streamBrightness_ != brightness) {
            streamBrightness_ = brightness;
            screenDirty_ = true;
        }
        const bool sameInput = (usesAudio(mode_) && usesAudio(mode)) || (usesScreen(mode_) && usesScreen(mode));
        if (!stopping() && mode != mode_ && sameInput && modeAvailable(mode)) {
            screenDirty_ = true;
            mode_ = mode;
            // The new sound effect starts afresh but keeps the beat it has learned.
            lighting::AudioLevels levels;
            levels.ear = levels_.ear;
            levels.paused = levels_.paused;
            levels_ = levels;
            motion_ = {};
            syncMonitor();
        }
        Q_EMIT changed();
        return;
    }
    if (awaitPortalCheck(mode, false, fromScene)) return;
    // A missing tool or capture support does not come back by retrying a restore.
    if (usesAudio(mode) && !SoundSource::available()) {
        if (!SoundSource::mayAppear()) restoreAttempts_ = 0;
        stop(tr("Sound effects need PipeWire or parec."));
        return;
    }
    if (usesScreen(mode) && !screenAvailable()) {
        restoreAttempts_ = 0;
        stop(tr("Screen color sync requires X11 or Wayland screen capture support."));
        return;
    }
    // The portal client needs GStreamer's PipeWire element; without it Qt's capture is the fallback.
    const bool portal = usesScreen(mode) && portalCapture() && pipewire_ == Plugin::Found;
    if (usesScreen(mode) && portalCapture() && !portal && !qtCaptureUsable()) {
        restoreAttempts_ = 0;
        stop(tr("Screen capture on Wayland needs the GStreamer PipeWire plugin (pipewiresrc)."));
        return;
    }
    paletteClock_.start();
    streamBrightness_ = brightness;
    mode_ = mode;
    restoreStream_ = !access_.granted();
    streamSession_ = 0;
    status_ = tr("Starting live lighting…");
    startup_.start(usesScreen(mode) ? 90000 : 10000);
    tick_.start(25);
    Q_EMIT changed();
    if (usesAudio(mode)) {
        sound_->start();
        output_->start();
        return;
    }
    syncMonitor();
    if (mode == Mode::ResourceReactive) {
        startHelper();
        return;
    }
    if (portal) {
        startPortal();
        return;
    }
#ifdef CENTURION_SCREEN_CAPTURE
    if (QGuiApplication::platformName().startsWith(QStringLiteral("wayland"))) {
        if (!screen_) {
            screen_ = std::make_unique<ScreenCapture>();
            screen_->session.setScreenCapture(&screen_->capture);
            screen_->session.setVideoSink(&screen_->sink);
            // A retry would open the desktop's screen chooser again: report these at once.
            connect(&screen_->capture, &QScreenCapture::errorOccurred, this, [this](QScreenCapture::Error, const QString &error) {
                if (!usesScreen(mode_)) return;
                restoreAttempts_ = 0;
                stop(tr("Screen capture unavailable: %1").arg(error));
            });
            connect(&screen_->capture, &QScreenCapture::activeChanged, this, [this](bool active) {
                if (active || !usesScreen(mode_)) return;
                restoreAttempts_ = 0;
                stop(tr("Screen capture ended."));
            });
            connect(&screen_->sink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
                if (!usesScreen(mode_) || !frame.isValid()) return;
                screen_->pending = frame;
                captureScreen();
            });
        }
        screen_->capture.start();
    }
#endif
}

void ReactiveLighting::startHelper() {
    if ((!access_.granted() && !restoreStream_) || helper_->state() != QProcess::NotRunning || mode_ == Mode::Off) return;
    const auto pkexec = privileged::pkexecPath();
    if (pkexec.isEmpty()) {
        restoreAttempts_ = 0;
        stop(tr("Live lighting requires local access to the LampArray device."));
        return;
    }
    startup_.start(90000);
    status_ = tr("Waiting for authorization to use live lighting…");
    QStringList arguments{QStringLiteral("--disable-internal-agent"), privileged::helperPath(QStringLiteral("lighting-helper")),
                          QStringLiteral("stream"), QStringLiteral("--layout")};
    // With keyboard lighting unlocked the helper waits for a start signal, sent only while that session is still
    // open. A locked scene or launch restore has no session: the stream starts as soon as pkexec has authorized it.
    if (restoreStream_) streamSession_ = RestoreSession;
    else arguments << QStringLiteral("--wait-start");
    helper_->start(pkexec, arguments);
    Q_EMIT changed();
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
        if (reply.value("ready").toBool()) {
            if (mode_ != Mode::Off && access_.granted() && !streamSession_ && helper_->state() == QProcess::Running) {
                if (helper_->write("start\n", 6) == 6) streamSession_ = access_.session();
                startup_.start(10000);
            }
            continue;
        }
        if (mode_ == Mode::Off) {
            if (streamSession_ && !reply.value("ok").toBool() && status_.isEmpty()) {
                status_ = tr("Keyboard restoration could not be confirmed.");
                Q_EMIT failed(status_);
                Q_EMIT changed();
            }
            continue;
        }
        if (!reply.value("ok").toBool()) {
            const auto error = reply.value("error").toString();
            if (reply.value("denied").toBool()) stop(tr("Live lighting requires local access to the LampArray device."));
            else if (error.isEmpty()) stop(tr("The lighting helper returned an invalid lamp layout."));
            else recover(tr("Lighting helper: %1").arg(error));
            continue;
        }
        if (const double beat = reply.value("beat_us").toDouble(); beat > 0) {
            beatSeconds_ = std::clamp(beat / 1e6, 0.001, 0.2);
            continue;
        }
        if (streamSession_ && reply.value("streaming").toBool()) {
            layout_ = lighting::streamLayout(reply);
            if (layout_.lamps.isEmpty()) stop(tr("The lighting helper returned an invalid lamp layout."));
            else {
                userStream_ = reply.value("user_stream").toBool();
                beatFrames_ = reply.value("beats").toBool();
                if (!userStream_ && streamSession_ != access_.session()) {
                    stop({});
                    continue;
                }
                const QJsonObject keep{{"lamps", reply.value("lamps")}, {"layout", reply.value("layout")},
                                       {"min_update_us", reply.value("min_update_us")}};
                guiSettings().setValue(QLatin1String(LayoutKey), QJsonDocument(keep).toJson(QJsonDocument::Compact));
                previewLayout_ = layout_;
                resource_->setLayout(layout_);
                tick_.setInterval(std::min(layout_.intervalMs, 250));
                startup_.stop();
                restoreAttempts_ = 0;
                streamedSince_.start();
                remember(mode_);
                status_.clear();
                if (usesScreen(mode_)) captureScreen();
                Q_EMIT changed();
                if (const QString id = streamingMode(); !id.isEmpty()) Q_EMIT streaming(id);
            }
        }
    }
    if (reply_.size() > maxReply) {
        reply_.clear();
        if (mode_ != Mode::Off) stop(tr("The lighting helper returned an invalid lamp layout."));
    }
}

bool ReactiveLighting::frameDue(bool beat) const {
    return !layout_.lamps.isEmpty() && helper_->state() == QProcess::Running && helper_->bytesToWrite() == 0
        && (beat || !lastRender_.isValid() || lastRender_.elapsed() + FrameSlackMs >= layout_.intervalMs);
}

// The time the effect advances by in this frame: the real time since the previous one.
double ReactiveLighting::frameSeconds() {
    // In nanoseconds: rounded down to whole milliseconds, the ear's clock would lose a second a minute.
    const double seconds = lastRender_.isValid() ? lastRender_.nsecsElapsed() / 1e9 : lighting::EffectTick;
    lastRender_.start();
    return seconds;
}

bool ReactiveLighting::hearing() const { return usesAudio(mode_) || lighting::hearsSound(mode_); }

int ReactiveLighting::syncOffset() const {
    return std::clamp(guiSettings().value(syncKey(output_->name()), 0).toInt(),
                      SyncDialog::Earliest, SyncDialog::Latest);
}

void ReactiveLighting::setLead() {
    if (!offset_) offset_ = syncOffset();
    // The setting belongs to the output. What the microphone hears has sounded already.
    const int offset = sound_->input() == SoundSource::Input::Microphone ? 0 : *offset_;
    const double lead = (beatFrames_ && beatSeconds_ > 0 ? CaptureSeconds + beatSeconds_ : lighting::SoundEar::Lead) - offset / 1000.0;
    levels_.ear.lead = std::max(0.0, lead);
    held_ = std::max(0.0, -lead);
}

void ReactiveLighting::awaitBeat() {
    // Further ahead than a frame takes, and near enough that another frame corrects it.
    const double next = levels_.ear.next();
    if (next > 0.3) {
        beat_.stop();
        return;
    }
    const int ms = int(std::ceil(next * 1000));
    beat_.start(ms);
    if (beatFrames_) helper_->write(QByteArray("n" + QByteArray::number(ms) + '\n'));
}

bool ReactiveLighting::rotates(Mode mode) const { return usesScreen(mode) ? rotateScreen_ : rotateColors_; }

std::optional<double> ReactiveLighting::paletteTurns() const {
    if (!rotates(mode_)) return {};
    constexpr int cycleMs = 16000;
    return double(paletteClock_.elapsed() % cycleMs) / cycleMs;
}

// The samples to hear now: those that came since the last call, and before them older ones up to `atLeast` bytes. The
// newest `held_` seconds wait for a later frame. Empty while nothing flows.
QByteArray ReactiveLighting::freshSound(qsizetype atLeast) {
    const qsizetype held = qsizetype(held_ * lighting::AudioRate) * lighting::AudioSampleBytes;
    if (const QByteArray came = sound_->take(); !came.isEmpty()) {
        if (monitorRetries_ == 0 && usesScreen(mode_)) {  // heard again: the warning is over
            status_.clear();
            Q_EMIT changed();
        }
        monitorRetries_ = MonitorRetries;
        unheard_ = std::min(unheard_ + came.size(), held + lighting::AudioRate / 4 * lighting::AudioSampleBytes);
        pcm_ = (pcm_ + came).right(std::max(unheard_, held + lighting::AudioBlockBytes));
        lastAudio_.start();
    }
    levels_.fresh = 0;
    if (!lastAudio_.isValid() || lastAudio_.elapsed() >= 75) return {};
    const auto waiting = std::min(pcm_.size(), held), fresh = std::max<qsizetype>(0, std::min(unheard_, pcm_.size()) - waiting);
    unheard_ = std::min(unheard_, waiting);
    levels_.fresh = int(fresh / lighting::AudioSampleBytes);
    if (pcm_.size() - waiting < atLeast) return {};
    return pcm_.chopped(waiting).right(std::max(atLeast, fresh));
}

void ReactiveLighting::renderAudio(bool beat) {
    if (!usesAudio(mode_) || resting_ || !frameDue(beat)) return;
    setLead();
    // While playback is flowing: everything new since the last frame, and at least the newest 1024 samples (21 ms).
    const QByteArray block = freshSound(lighting::AudioBlockBytes);
    levels_.seconds = frameSeconds();
    undrawn_ += levels_.seconds;
    bool hasSignal;
    const unsigned beats = levels_.ear.beat.count;
    lighting::hearAudio(layout_, block, levels_, mode_, rotates(mode_), &hasSignal);
    if (hasSignal) lastSignal_.start();
    if (hasSignal && levels_.paused && pausedAt_.elapsed() > 2000) levels_.paused = false;  // something else plays
    const bool sounds = lastSignal_.isValid() && lastSignal_.elapsed() < 750;
    const QString status = sound_->input() == SoundSource::Input::Microphone
        ? (sounds ? tr("Following the microphone or line input.") : tr("Waiting for sound from the microphone or line input…"))
        : (sounds ? tr("System playback detected.") : tr("Waiting for sound from the default playback output…"));
    if (status_ != status) {
        status_ = status;
        Q_EMIT changed();
    }
    if (!sync_ && onBattery() && !lighting::thriftyFrame(levels_, drawnBeats_, undrawn_)) return awaitBeat();
    drawnBeats_ = levels_.beats[0].count;
    auto frame = sync_ ? lighting::syncFrame(layout_, levels_) : lighting::drawSound(layout_, mode_, levels_);
    lighting::limitFlashes(frame, flashes_, std::exchange(undrawn_, 0));
    const bool shown = submitFrame(frame, levels_.ear.beat.count != beats);
    awaitBeat();  // after the frame: submitFrame sends none while the announcement is still on its way
    if (shown && !flashes_.held && levels_.idle >= 1 && levels_.colorBlend >= 1 && (levels_.paused || levels_.ear.quiet() >= RestAfterSeconds)) rest();
}

void ReactiveLighting::chooseInput(SoundSource::Input input) {
    if (input == sound_->input()) return;
    sound_->setInput(input);
    levels_.newSong();
    levels_.paused = false;
    pcm_.clear();
    unheard_ = 0;
    Q_EMIT changed();
}

// The calm picture is on the keyboard and the helper keeps it there. Until something plays there is nothing to do.
void ReactiveLighting::rest() {
    resting_ = true;
    tick_.stop();
    beat_.stop();
    sound_->rest(true);
}

void ReactiveLighting::wake() {
    if (!std::exchange(resting_, false)) return;
    sound_->rest(false);
    tick_.start();
    renderAudio();
}

// Whether to save power now. The adapter is looked at every few seconds, and only while an effect runs.
bool ReactiveLighting::onBattery() {
    if (!saveOnBattery_) return false;
    if (!batteryRead_.isValid() || batteryRead_.elapsed() >= BatteryReadMs) {
        batteryRead_.start();
        battery_ = scenes::onAc(true) == std::optional(false);
    }
    return battery_;
}

void ReactiveLighting::startPortal() {
    if (!portal_) {
        portal_ = new ScreenPortal(this);
        // Every picture replaces the last one kept: it is drawn at once when the controller is ready, and
        // by the tick otherwise, so the final picture of a change is never lost to the rate limit.
        connect(portal_, &ScreenPortal::frame, this, [this](const QImage &image) {
            if (usesScreen(mode_)) screenImage(image);
        });
        // A restore at login tries again when the portal itself was not reachable yet. An answer of the
        // desktop (dialog dismissed, refused) is final: a retry would only open the chooser again.
        connect(portal_, &ScreenPortal::failed, this, [this](const QString &error, bool retryable) {
            if (!usesScreen(mode_)) return;
            if (!retryable) restoreAttempts_ = 0;
            // An ended capture is not tried again on its own: the user may have stopped the screen sharing.
            if (retryable) recover(error);
            else stop(error);
        });
    }
    portal_->start();
}

void ReactiveLighting::captureScreen() {
    if (portal_ && portal_->running()) {
        renderScreen();  // the portal pushes pictures; the tick keeps the animated effects going
        return;
    }
    if (QGuiApplication::platformName() == QStringLiteral("xcb") && !grabbing_ &&
        (!screenRate_.isValid() || screenRate_.elapsed() + FrameSlackMs >= layout_.intervalMs)) {
        screenRate_.start();
        grabbing_ = true;
        // A full screen takes tens of milliseconds to copy and shrink. Qt allows pixmaps off the GUI thread on xcb.
        grabs_.start([this, screen = QGuiApplication::primaryScreen(), stream = stream_] {
            const QImage image = screen ? lighting::screenPicture(screen->grabWindow(0).toImage()) : QImage{};
            QMetaObject::invokeMethod(this, [this, image, stream] {
                grabbing_ = false;
                if (stream != stream_) return; // stopped meanwhile
                if (image.isNull()) stop(tr("Screen capture ended."));
                else screenImage(image);
            }, Qt::QueuedConnection);
        });
    }
#ifdef CENTURION_SCREEN_CAPTURE
    // Keep only the latest portal frame while the controller is busy. The timer also
    // consumes it if the desktop stops producing frames immediately after a change.
    const bool starting = layout_.lamps.isEmpty() &&
        (!screenRate_.isValid() || screenRate_.elapsed() >= layout_.intervalMs);
    if (screen_ && screen_->pending.isValid() && (starting || frameDue())) {
        screenRate_.start();
        const QImage image = screen_->pending.toImage();
        screen_->pending = {};
        screenImage(image);
        return;
    }
#endif
    renderScreen();
}

void ReactiveLighting::screenImage(const QImage &image) {
    if (image.isNull()) return;
    screenDirty_ = true;
    captured_ = lighting::screenPicture(image);
    startHelper();
    // Show a new picture at once instead of at the next tick.
    renderScreen();
}

void ReactiveLighting::renderScreen(bool beat) {
    if (captured_.isNull() || !frameDue(beat)) return;
    // An effect that has come to rest on a still picture has nothing new to show.
    const bool animated = rotates(mode_) || flashes_.held || !motion_.show || !motion_.show->resting();
    if (!beat && !screenDirty_ && !animated) return;
    motion_.seconds = frameSeconds();
    const unsigned beats = levels_.ear.beat.count;
    listen(motion_.seconds);
    auto frame = lighting::screenFrame(layout_, captured_, mode_, &motion_, paletteTurns());
    lighting::limitFlashes(frame, flashes_, motion_.seconds);
    if (rearOnly_) lighting::overlay(frame, lighting::rearOnlyOverlay(layout_, lettersColor_, wasdColor_));
    if (submitFrame(frame, levels_.ear.beat.count != beats)) screenDirty_ = false;
    if (lighting::hearsSound(mode_)) awaitBeat();
}

// What the screen and sound effects hear: every sample since the last frame goes through the same ear as the sound
// effects. Without a monitor they stay at zero and the effect follows the picture alone.
void ReactiveLighting::listen(double seconds) {
    motion_.sound = {};
    if (!lighting::hearsSound(mode_)) return;
    setLead();
    const QByteArray block = freshSound(0);
    auto &ear = levels_.ear;
    ear.hear(block, std::clamp(seconds, 0.0, 0.5));
    motion_.sound = {ear.level[lighting::SoundEar::Bass], ear.level[lighting::SoundEar::Mid], ear.level[lighting::SoundEar::Treble],
                     ear.pulse(ear.beat, 0.07, 0.12), ear.beat.count};
}

// A change between screen effects keeps the capture; only the monitor is started or stopped.
void ReactiveLighting::syncMonitor() {
    if (!usesScreen(mode_)) return;
    if (!lighting::hearsSound(mode_)) {
        sound_->stop();
        output_->stop();
        beat_.stop();
        pcm_.clear();
    } else if (SoundSource::available() && !sound_->running()) {
        sound_->start();
        output_->start();
    }
}

// The helper shows the newest frame at the controller's pace and drops older ones, so a frame is
// written whenever the pipe is drained. The previews draw exactly the frame the keyboard was sent.
bool ReactiveLighting::submitFrame(const QByteArray &source, bool beat) {
    if (!userStream_ && !access_.granted()) return false;
    if (source.isEmpty()) return false;
    if (helper_->state() != QProcess::Running || helper_->bytesToWrite() != 0) return false;
    // Frames contain six hex digits per lamp and a final newline. Scale
    // encoded RGB only, without touching the controller's stored brightness.
    // One pass into a buffer that keeps its capacity (lighting::scaleFrame).
    const bool scaled = streamBrightness_ >= 0 && streamBrightness_ < lighting::MAX_BRIGHTNESS;
    if (scaled) {
        lighting::scaleFrame(source, streamBrightness_, lighting::MAX_BRIGHTNESS, scaled_);
        if (scaled_.isEmpty()) return false;
    }
    const QByteArray &frame = scaled ? scaled_ : source;
    if (frame == previousFrame_) return true;
    if (beat && beatFrames_) helper_->write("!", 1);
    if (helper_->write(frame) == frame.size()) {
        // Swapped, not copied: the scaled buffer then holds the older frame's storage for the next one.
        if (scaled) previousFrame_.swap(scaled_);
        else previousFrame_ = source;
        Q_EMIT frameShown();
        if (mode_ == Mode::ResourceReactive) resource_->shown(previousFrame_);
        return true;
    }
    return false;
}

void ReactiveLighting::stop(const QString &status) {
    const bool retry = !status.isEmpty() && restoreAttempts_ > 0;
    mode_ = Mode::Off;
    ++stream_;
    userStream_ = false;
    restoreStream_ = false;
    status_ = retry ? tr("%1 Trying again…").arg(status) : status;
    startup_.stop();
    tick_.stop();
    beat_.stop();
    beatFrames_ = false;
    beatSeconds_ = held_ = 0;
    output_->stop();
    if (sync_) sync_->reject();
    layout_ = {};
    pcm_.clear();
    unheard_ = 0;
    resting_ = false;
    undrawn_ = 0;
    captured_ = {};
    previousFrame_.clear();
    Q_EMIT frameShown();
    resource_->shown({});
    reply_.clear();
    screenRate_.invalidate();
    lastRender_.invalidate();
    lastAudio_.invalidate();
    lastSignal_.invalidate();
    levels_ = {};
    motion_ = {};
    flashes_ = {};
    if (portal_) portal_->stop();
#ifdef CENTURION_SCREEN_CAPTURE
    if (screen_) {
        screen_->capture.stop();
        screen_->pending = {};
    }
#endif
    sound_->stop();
    if (helper_->state() != QProcess::NotRunning && !stopTimer_.isActive()) {
        helper_->closeWriteChannel();
        stopTimer_.start(1500);
    }
    if (retry) restore_.start(recovering_ ? RecoverDelaysMs[std::min(recoverTries_, RecoverTries - 1)] : RestoreRetryMs);
    else if (!status_.isEmpty()) Q_EMIT failed(status_);
    Q_EMIT changed();
}

void ReactiveLighting::recover(const QString &reason) {
    // One that never reached the keyboard has the attempts it was started with.
    if (mode_ != Mode::Off && !layout_.lamps.isEmpty()) {
        if (streamedSince_.hasExpired(RecoverResetMs)) recoverTries_ = 0;
        saved_ = mode_;
        savedBrightness_ = streamBrightness_;
        recovering_ = true;
        restoreAttempts_ = RecoverTries - recoverTries_;
    }
    stop(reason);
}

void ReactiveLighting::prepareForSleep(bool sleeping) {
    if (sleeping) return;
    if (mode_ != Mode::Off && !layout_.lamps.isEmpty()) {
        saved_ = mode_;
        savedBrightness_ = streamBrightness_;
        stop({});
    } else if (!recovering_ || restoreAttempts_ <= 0) {
        return;  // nothing ran, or it is only starting
    }
    recovering_ = true;
    recoverTries_ = 0;
    restoreAttempts_ = RecoverTries;
    status_ = tr("Restarting the live effect after sleep…");
    restore_.start(RestoreDelayMs);
    Q_EMIT changed();
}

void ReactiveLighting::finishShutdown() {
    grabs_.waitForDone();
    if (mode_ != Mode::Off) stop({});
    if (helper_->state() != QProcess::NotRunning) helper_->waitForFinished(1000);
    sound_->waitForEnd(1000);
}
