#pragma once

#include "lightingframes.h"
#include "lightingsources.h"
#include "resourcereactive.h"
#include <QElapsedTimer>
#include <QObject>
#include <QProcess>
#include <QThreadPool>
#include <QTimer>
#include <memory>

class LightingAccess;
class QMenu;
class QWidget;
class ScreenPortal;

class ReactiveLighting : public QObject {
    Q_OBJECT
public:
    explicit ReactiveLighting(LightingAccess &access, QObject *parent = nullptr);
    ~ReactiveLighting() override;
    /// The Live effects section: the effect gallery, rotation, status and the keyboard as the effect lights it.
    QWidget *liveEffectsPage(QWidget *parent);
    /// The Resource Reactive section: start / stop, its gauges and the keys they use.
    QWidget *resourcePage(QWidget *parent);
    void addMenuActions(QMenu *menu);
    /// Resumes the last effect at launch. Keyboard lighting is not unlocked for it: the stream alone is
    /// authorized through pkexec (without a password for an administrator at the machine). Where that is
    /// refused, the effect resumes when the user unlocks keyboard lighting.
    void restoreSaved();
    QList<QPair<QString, QString>> sceneModes() const;
    /// What a scene effect id captures: "screen" (screen sharing), "audio" (system playback), or empty.
    static QString captureInput(const QString &id);
    bool selectSceneMode(const QString &id, QString *error = nullptr, int brightness = -1);

    /// The effect a running stream shows (a sceneModes() id), empty while none streams.
    QString streamingMode() const;
    /// The effect on its way (waiting for the running one to stop, for the capture check, or starting), else empty.
    QString requestedMode() const;

    Q_SIGNAL void failed(const QString &error);
    /// A stream started and reached the keyboard; `id` is its sceneModes() id.
    Q_SIGNAL void streaming(const QString &id);

private:
    using Mode = lighting::LiveMode;
    struct ScreenCapture;

    void select(Mode mode, bool fromScene = false);
    void remember(Mode mode);
    void start(Mode mode, bool fromScene = false);
    void stop(const QString &status);
    /// The running stream lost its keyboard or its sound source: stop(), then try the same effect again a few times.
    void recover(const QString &reason);
    void startHelper();
    void readHelper();
    void readAudio();
    /// `input`: something new to show has just arrived; else the timer keeps the effect moving.
    bool frameDue(bool input = false) const;
    double frameSeconds();
    /// The effect the page is about: the one starting, or else the running one.
    Mode shownMode() const { return pending_ != Mode::Off ? pending_ : probeFor_ != Mode::Off ? probeFor_ : mode_; }
    bool rotates(Mode mode) const;
    std::optional<double> paletteTurns() const;
    void renderAudio(bool input = false);
    bool submitFrame(const QByteArray &frame);
    void captureScreen();
    void startPortal();
    void screenImage(const QImage &image);
    void renderScreen();
    void renderResource(bool input = false);
    void finishShutdown();
    /// logind's signal: after a wake the running effect starts anew, the keyboard may have gone back to its own mode.
    Q_SLOT void prepareForSleep(bool sleeping);
    QString audioTool() const;
    bool screenAvailable() const;
    bool awaitPortalCheck(Mode mode, bool choice, bool fromScene = false);
    bool modeAvailable(Mode mode) const;
    bool canSelect(Mode mode) const;
    void startPending();
    QWidget *statusLine(QWidget *parent);
    QList<QPair<Mode, QString>> modes() const;
    bool stopping() const {
        return mode_ == Mode::Off &&
            (helper_->state() != QProcess::NotRunning || audio_.state() != QProcess::NotRunning);
    }

    Q_SIGNAL void changed();
    /// A frame reached the keyboard, or the stream stopped (previousFrame_ is empty).
    Q_SIGNAL void frameShown();

    LightingAccess &access_;
    LightingSources *const sources_;
    ResourceReactive *const resource_;
    QProcess *const helper_ = new QProcess;
    QProcess audio_;
    QTimer startup_;
    QTimer tick_;
    QTimer stopTimer_;
    QTimer restore_;
    QElapsedTimer lastAudio_;
    QElapsedTimer lastSignal_;
    QElapsedTimer lastRender_;
    QElapsedTimer screenRate_;
    QElapsedTimer paletteClock_;
    bool rotateColors_, rotateScreen_;
    /// Screen effects on the rear strip only; letter keys and W A S D get these fixed colours.
    bool rearOnly_ = false;
    QRgb lettersColor_ = qRgb(0xff, 0xff, 0xff), wasdColor_ = qRgb(0xff, 0x30, 0x30);
    bool screenDirty_ = false;
    /// The helper asks for each frame when the controller is about to be ready for it (`paced_`), and has asked for one
    /// that has not been sent yet (`due_`). A helper that does not ask gets frames at the controller's interval.
    bool paced_ = false, due_ = false;
    lighting::AudioLevels levels_;
    lighting::MotionHistory motion_;
    lighting::FrameHistory history_;
    std::unique_ptr<ScreenCapture> screen_;
    ScreenPortal *portal_ = nullptr;
    lighting::LampLayout layout_;
    /// The layout the preview draws: the running stream's, else the last one seen.
    lighting::LampLayout previewLayout_;
    QByteArray reply_, pcm_, previousFrame_;
    qsizetype freshBytes_ = 0;  // playback received since the last frame
    QByteArray scaled_;  // the brightness-scaled frame, reused (submitFrame)
    QImage captured_;
    bool grabbing_ = false;    // X11: a picture of the screen is being taken in grabs_
    unsigned stream_ = 0;      // grows with every stop(): a picture taken for an earlier stream is dropped
    QString status_;
    Mode mode_ = Mode::Off;
    Mode saved_ = Mode::Off;
    /// An effect that needs another input than the running one: started once the running one has stopped.
    Mode pending_ = Mode::Off;
    bool pendingScene_ = false;
    // Keep the active gain unchanged during a Wayland probe or input switch.
    int requestedBrightness_ = -1;
    int streamBrightness_ = -1;
    /// The stream brightness saved with the effect (remember) and used by the launch restore; -1 = full.
    int savedBrightness_ = -1;
    bool restoreStart_ = false;  // start() runs for the launch restore
    int restoreAttempts_ = 0;
    bool recovering_ = false;  // the attempts are recover()'s, not the launch restore's
    int recoverTries_ = 0;     // made so far; a stream that lasts starts the count again
    QElapsedTimer streamedSince_;
    /// GStreamer's pipewiresrc, which the Wayland portal client needs: checked once, without blocking, before
    /// the first screen effect replaces anything. `probeFor_` is the effect waiting for it (Off once another
    /// choice came in: the answer then starts nothing), `probeChoice_` whether it was chosen or restored.
    enum class Plugin { Unknown, Checking, Found, Missing };
    Plugin pipewire_ = Plugin::Unknown;
    Mode probeFor_ = Mode::Off;
    bool probeChoice_ = false;
    bool probeScene_ = false;
    quint64 streamSession_ = 0; // Lighting access session that authorized start.
    bool userStream_ = false;
    /// The running or starting effect is a launch restore or scene request while keyboard lighting is locked: its helper is
    /// authorized by pkexec alone, with no lighting access session to bind it to.
    bool restoreStream_ = false;
    QThreadPool grabs_; // last: its destructor waits for a picture that is still being taken
};
