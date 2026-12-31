#pragma once

#include "lightingframes.h"
#include "lightingsources.h"
#include "resourcereactive.h"
#include "songwatch.h"
#include "soundsource.h"
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QThreadPool>
#include <QTimer>
#include <memory>
#include <optional>

class LightingAccess;
class QGroupBox;
class QMenu;
class QScrollArea;
class QWidget;
class ScreenPortal;
class SoundOutput;
class SyncDialog;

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
    /// Selection or stream state changed; observers should read requestedMode().
    Q_SIGNAL void changed();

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
    void chooseInput(SoundSource::Input input);
    void rest();
    void wake();
    bool onBattery();
    void syncMonitor();
    void listen(double seconds);
    QByteArray freshSound(qsizetype atLeast);
    /// How early the light has to be for this keyboard and this output; before every use of the ear.
    void setLead();
    /// Has the next expected beat drawn when it is due, and has the keyboard kept free for it.
    void awaitBeat();
    int syncOffset() const;
    void openSync(QWidget *parent);
    /// "128 BPM · locked" and the key of the sync dialog.
    QWidget *rhythmLine(QWidget *parent);
    bool hearing() const;
    bool frameDue(bool beat = false) const;
    double frameSeconds();
    /// The effect the page is about: the one starting, or else the running one.
    Mode shownMode() const { return pending_ != Mode::Off ? pending_ : probeFor_ != Mode::Off ? probeFor_ : mode_; }
    bool rotates(Mode mode) const;
    std::optional<double> paletteTurns() const;
    void renderAudio(bool beat = false);
    /// `beat`: the frame has a new beat, its keys go first.
    bool submitFrame(const QByteArray &frame, bool beat = false);
    void captureScreen();
    void startPortal();
    void screenImage(const QImage &image);
    void renderScreen(bool beat = false);
    void finishShutdown();
    /// logind's signal: after a wake the running effect starts anew, the keyboard may have gone back to its own mode.
    Q_SLOT void prepareForSleep(bool sleeping);
    bool screenAvailable() const;
    bool awaitPortalCheck(Mode mode, bool choice, bool fromScene = false);
    bool modeAvailable(Mode mode) const;
    bool canSelect(Mode mode) const;
    void startPending();
    QWidget *statusLine(QWidget *parent);
    // The Live effects page, built in this order (reactivelighting_page.cpp).
    struct LivePage;
    void buildControls(LivePage &ui);
    void fillEffectList(LivePage &ui, QGroupBox *box, bool sound);
    void fillGallery(LivePage &ui, QGroupBox *box, bool sound);
    void buildScreenArea(LivePage &ui);
    QGroupBox *buildPreview(LivePage &ui);
    QWidget *arrangeStudio(LivePage &ui, QScrollArea *scroll, QGroupBox *keyboard, QWidget *parent);
    void refreshLivePage(const LivePage &ui);
    bool canDim() const;
    bool stopping() const {
        return mode_ == Mode::Off &&
            (helper_->state() != QProcess::NotRunning || sound_->running());
    }

    /// A frame reached the keyboard, or the stream stopped (previousFrame_ is empty).
    Q_SIGNAL void frameShown();

    LightingAccess &access_;
    LightingSources *const sources_;
    ResourceReactive *const resource_;
    QProcess *const helper_ = new QProcess;
    SoundSource *const sound_;
    SongWatch *const songs_;
    QTimer startup_;
    QTimer tick_;
    QTimer stopTimer_;
    QTimer restore_;
    QTimer beat_;  // goes off when the next beat is to be drawn
    QElapsedTimer lastAudio_;
    QElapsedTimer lastSignal_;
    QElapsedTimer lastRender_;
    QElapsedTimer screenRate_;
    QElapsedTimer paletteClock_;
    bool rotateColors_, rotateScreen_;
    /// "Save power on battery": sound effects then draw on the beat and twice between two beats.
    bool saveOnBattery_;
    bool battery_ = false;  // running on it, as of batteryRead_
    QElapsedTimer batteryRead_;
    QElapsedTimer pausedAt_;
    unsigned drawnBeats_ = 0;
    double undrawn_ = 0;  // seconds heard since the last frame that was drawn
    /// Nothing has played for a while and the calm picture is on the keyboard: no frames until sound or a choice comes.
    bool resting_ = false;
    /// Screen effects on the rear strip only; letter keys and W A S D get these fixed colours.
    bool rearOnly_ = false;
    QRgb lettersColor_ = qRgb(0xff, 0xff, 0xff), wasdColor_ = qRgb(0xff, 0x30, 0x30);
    bool screenDirty_ = false;
    lighting::AudioLevels levels_;
    /// The helper knows frames on a beat, and how long it says sending one takes (seconds, 0 = not known yet).
    bool beatFrames_ = false;
    double beatSeconds_ = 0;
    /// Sound is held back by this much before it is heard, where it reaches the ear later than any light could.
    double held_ = 0;
    SoundOutput *const output_;
    /// The light against the sound in ms, for the output in use; the open dialog tries out another one.
    std::optional<int> offset_;
    QPointer<SyncDialog> sync_;
    lighting::MotionHistory motion_;
    lighting::FlashHistory flashes_;
    std::unique_ptr<ScreenCapture> screen_;
    ScreenPortal *portal_ = nullptr;
    lighting::LampLayout layout_;
    /// The layout the preview draws: the running stream's, else the last one seen.
    lighting::LampLayout previewLayout_;
    QByteArray reply_, previousFrame_;
    QByteArray pcm_;  // the newest samples: those held back, and before them as many as a spectrum needs
    qsizetype unheard_ = 0;  // bytes at the end of pcm_ that no frame has heard yet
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
    // Restarts of a screen effect's audio monitor that are left before it is given up.
    static constexpr int MonitorRetries = 5, MonitorRetryMs = 2000;
    int monitorRetries_ = MonitorRetries;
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
